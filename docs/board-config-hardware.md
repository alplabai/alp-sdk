# `board.yaml` hardware-revision tracking

How the SDK detects "wrong firmware for this hardware": the
build-time `hw_revisions:` / SDK-version window check, the runtime
on-module EEPROM manifest check, and the per-chip `assembled:`
flag that lets one SoM SKU cover multiple BOM populations.

See [`docs/board-config.md`](board-config.md) for the landing page.

## Hardware revision tracking

Every released SoM family and every released board carries a
`hw_revisions:` table.  The SDK uses it to detect "wrong firmware
for this hardware" two ways:

- **Build-time** -- each `hw_revisions:` entry carries a
  `[min_sdk_version, max_sdk_version]` window; the loader compares it
  against [`metadata/sdk_version.yaml`](../metadata/sdk_version.yaml)
  and refuses (`SdkRevisionUnsupported`, exit code 3 from
  `scripts/validate_board_yaml.py`) when the running SDK falls
  outside it.  Separately, an `hw_rev` that isn't a key in the
  resolved table at all -- a typo, or a revision newer than the
  installed SDK -- refuses too (`SdkRevisionUnknown`, exit code 4),
  rather than silently falling back to base-revision overrides.  A
  revision that EXISTS but is declared `status: reserved`,
  `status: tbd`, or carries no `status` key at all also refuses
  (`SdkRevisionNotBuildable`, exit code 5) --
  [#1025](https://github.com/alplabai/alp-sdk/issues/1025).  Every
  other declared status (`production`, `preview`, `preliminary`,
  `deprecated`) resolves and builds normally.
- **Runtime** -- the on-module EEPROM manifest is the SDK's one
  authoritative runtime identity check: `alp_hw_info_read()` reads
  the SoM's on-module 24C128 EEPROM (the AEN family populates one by
  default) for an authoritative MPN string + `hw_rev` + serial + mfg
  date -- the production-test flow writes the manifest; the SDK
  itself only reads and integrity-checks it (magic + schema_version +
  CRC32).  Matching it against the firmware build (`board.yaml`'s
  `som.sku` / `hw_rev`, via the generated `ALP_HW_BUILD_SOM_SKU` /
  `ALP_HW_BUILD_SOM_HW_REV`) with SKU precision, or as a hard
  boot-refusing failure, is still an explicit call the application
  makes (`alp_hw_info_assert_matches_build()` -- typically halt) --
  see below.  Separately (issue #1853), the SDK's own boot banner
  (`CONFIG_ALP_SDK_BANNER`, on by default) now does a narrower version
  of this automatically: it compares the live manifest's `hw_rev`
  against `CONFIG_ALP_SDK_SOM_HW_REV` (the hw_rev this firmware build
  resolved; some E1M pads physically route to a different chip
  depending on `hw_rev`, e.g. the AEN family's IO8/IO10/IO21) and
  prints a loud warning on a disagreement, without refusing to boot; a
  factory-fresh module's NOT_PROVISIONED read never reaches this check.
  A production build that would rather halt than risk driving a pad on
  the wrong chip opts in via `CONFIG_ALP_SDK_HW_REV_MISMATCH_FATAL`.
  That halt happens at `APPLICATION` init level: it stops `main()` and
  every pad the application dispatches, but most device pinctrl defaults
  and earlier `SYS_INIT`s (any camera-enable pad declared in DT, the
  som_power boot restore) have already configured their pads, and it
  does not fire on an unreadable or unprovisioned manifest
  ([#3162](https://github.com/alplabai/alp-sdk/issues/3162) tracks
  runtime `hw_rev` selection). It is a halt only under Zephyr's default
  fatal-error handler: with `CONFIG_RESET_ON_FATAL_ERROR=y` or an
  app-overridden `k_sys_fatal_error_handler()` it becomes a reboot loop
  that re-applies those early pad drives on every cycle.
  On an AEN target with the CC3501E GPIO proxy enabled
  (`CONFIG_ALP_SDK_GPIO_CC3501E_PROXY`), IO8/IO10/IO21 do not depend on
  the built `hw_rev` in this way: the image carries their routes for every
  buildable `hw_rev`, and the proxy uses the ones of the `hw_rev` in the
  manifest.  With a missing, unprovisioned or corrupt manifest, or an
  `hw_rev` the image has no routes for, `alp_gpio_open()` refuses the three
  pads with `ALP_ERR_NOSUPPORT`.  The built `hw_rev` can only refuse more
  of them: an image built for r2 refuses all three on an r1 module.  The
  banner still warns about a mismatch,
  because everything else in the image (devicetree, pinctrl) is built for
  one `hw_rev`, and `CONFIG_ALP_SDK_HW_REV_MISMATCH_FATAL=y` still halts:
  leave it off in an image that has to run on more than one revision.  See
  "Revision-dependent pads" in [`cc3501e-bridge.md`](cc3501e-bridge.md),
  [#2144](https://github.com/alplabai/alp-sdk/issues/2144) and
  [#3162](https://github.com/alplabai/alp-sdk/issues/3162).
  There is no SoM-side ADC cross-check (`<alp/hw_info.h>`).  A
  carrier/EVK board may
  separately encode its own revision on a board-side BOARD_ID
  resistor divider read over one ADC pin -- the `board_id:` sub-block
  lives under the *board* preset's `hw_revisions:` entry
  (`metadata/boards/<preset>.yaml`, not the SoM's
  `metadata/e1m_modules/` family file).  That carrier path is
  separate, optional, and independent of the SoM's identity; its
  runtime ADC decode is not implemented yet (`board_hw_rev` /
  `board_id_mv` in `alp_hw_info_t` are reserved for it -- see
  `include/alp/hw_info.h`).  Mismatch on the EEPROM check is the
  application's to act on (`alp_hw_info_assert_matches_build()` --
  typically halt); see [`docs/board-id.md`](board-id.md) for the
  manifest layout and read flow.

### Why one ADC pin on the carrier (instead of GPIO straps)

The E1M form factor has no spare GPIO pads for a carrier-side
board-ID resistor strap -- every pad is allocated by the spec.  A
single ADC channel with a resistor divider distinguishes up to ~8
carrier-board revisions at +/-100 mV bin radius (with 1 % resistors
on a 1.8 V rail); that is enough for many carrier respins and leaves
the rest of the GPIOs free for the application.  This is a
carrier/EVK-board mechanism only -- it says nothing about which SoM
is populated; the SoM's own identity is the EEPROM manifest above.
Per-rev resistor + voltage choices are documented in each *board*
preset's `board_id:` block; see
[`metadata/boards/e1m-evk.yaml`](../metadata/boards/e1m-evk.yaml) for
the E1M EVK's (channel still `TBD` pending the schematic's BOARD_ID
net assignment) and
[`metadata/boards/e1m-x-evk.yaml`](../metadata/boards/e1m-x-evk.yaml)
for the E1M-X EVK's (`adc_channel: E1M_X_ADC7`; divider resistor
values held in the private `alp-sdk-internal` repo per the
public/private split policy -- determined, not TBD).

### How the data is laid out

```
metadata/
├── sdk_version.yaml                            # SDK release version (the single source of truth)
├── e1m_modules/
│   ├── aen/hw-revisions.yaml                   # family-level revs (AEN family
│   │                                            #  shares one PCB; SKUs differ
│   │                                            #  by silicon only).  SoM
│   │                                            #  identity is EEPROM-only --
│   │                                            #  no `board_id:` block here.
│   ├── v2n/hw-revisions.yaml                   # V2N family revs (same: no board_id)
│   ├── v2n-m1/hw-revisions.yaml                # V2N-M1 family revs (mirrors V2N + DEEPX)
│   └── E1M-AEN801.yaml                     # MPN preset; `default_hw_rev: r2`
│                                                #  points into the family table.
└── boards/
    ├── e1m-evk.yaml                            # board preset; carries the
    │                                            #  carrier's own hw_revisions +
    │                                            #  default_hw_rev + `board_id:`
    │                                            #  (adc_channel TBD).
    ├── e1m-x-evk.yaml                          # V2N / V2N-M1 carrier board
    │                                            #  (`board_id.adc_channel:
    │                                            #  E1M_X_ADC7`; divider values
    │                                            #  TBD in alp-sdk-internal).
    └── custom-example.yaml                     # copy-friendly template
```

`board.yaml` overrides go in the `som.hw_rev` field (described in
the [`som` block](board-config-schema.md#som-block)) and the
`board.hw_rev` field (described under
[Board declaration -- Inline mode](board-config-schema.md#inline-mode-the-customer-path))
of the schema reference.  When `som.hw_rev` is omitted the SKU
preset's `default_hw_rev` is picked up automatically, and the build
prints an `alp-sdk: WARNING:` whenever the SoM family has more than
one buildable revision (every family has `r1` and `r2` today),
naming the revision it resolved to.  The build and its output are
the same either way; set `som.hw_rev:` to the revision of your
module so a later SDK that moves `default_hw_rev` cannot retarget
your build.

The carrier revision applies its routes from that one field. When the
board preset's `hw_revisions.<rN>` entry carries `route_overrides:` or
`route_removals:` (the `e1m-evk` `r3` entry, for the 2641-R3 EVK), the
build defines `ALP_<BOARD>_HW_REV_<REV>` (e.g. `ALP_E1M_EVK_HW_REV_R3`)
for every backend: in `CONFIG_COMPILER_OPT` for Zephyr, as a compile
definition for a baremetal slice, and as `ALP_SDK_BOARD_HW_REV_DEFINE`
in the Yocto `local.conf`. That macro selects the revision's block in the
generated `include/alp/boards/alp_<board>_routes.h`. The same overrides
drive the `pins:` cross-check, the camera-enable devicetree,
`--emit zephyr-board`, the `alp validate` camera checks, and
`--emit composed-route-table`, `carrier-netlist` and `dts-overlay`. The default revision, and any revision without route
or I2C device changes, emits nothing extra. A hand-added `-DALP_E1M_EVK_HW_REV_R3`
still works. A rev key with `-` maps to `_` in the macro (`r3-a` ->
`..._HW_REV_R3_A`). `ALP_BOARD_HW_REV_DEFINE` is a CMake cache variable,
so in a reused plain-CMake build directory dropping the `-D` keeps the old
revision; reconfigure from a clean build directory when you change it.

The carrier revision also applies its parts from that field. A
`hw_revisions.<rN>` entry can carry `populated_overrides:`, a map of part
to `true` or `false` that replaces those entries of the preset's
`populated:` block:

```yaml
hw_revisions:
  r3:
    status: preview
    populated_overrides:
      bmi323: false
      tcal9538: false
```

With `hw_rev: r3` the build then writes `CONFIG_ALP_SDK_CHIP_BMI323=n`,
and `--emit carrier-netlist` leaves the part out of the carrier BOM. To
use such a part anyway, for example on an external module, list it in the
project's `chips:`. A name that is not in the preset's `populated:` block
stops the build.

A part set to `false` also counts as `assembled: false` for each of its
`i2c_devices:` entries on that revision. Inside the revision's block, the
generated header removes the address and calibration macros and defines
them again with the `_NOT_ASSEMBLED` suffix.

`default_overrides:` replaces values of the preset's `defaults:` block;
`null` means the revision has none:

```yaml
    default_overrides:
      primary_imu: null
```

A key that is not in `defaults:` stops the build. So does a revision that
turns the `primary_imu` part off and does not override it.

`overlay_pins:` and `mux_enums:` are the same for every revision.
`tan build` needs a tan version that knows `populated_overrides`.

## Modular SoM: optional chip populations

The SoM YAML carries a per-chip **`assembled:`** flag for every entry
in its `i2c_devices:` topology so the SDK can express SoMs that ship
in multiple BOM variants (same SKU, different chip populations).
Three states:

| `assembled:`  | Meaning                                                                |
|---------------|------------------------------------------------------------------------|
| `true` *(default)* | Chip is always populated on every BOM variant of this SKU.       |
| `false`            | DNI (Do Not Install) -- the chip footprint exists but is empty.  |
| `"optional"`       | Per-BOM-variant -- some units have it, some don't.               |

Example (extract from `metadata/e1m_modules/E1M-V2N101.yaml`):

```yaml
i2c_devices:
  brd_i2c:
    devices:
      - { chip: rv3028c7,  role: rtc,           address_7bit: "0x52" }
      - { chip: act8760,   role: pmic_main_p0,  address_7bit: "0x25" }
      - { chip: tps628640, role: lpddr4x_0v6,   address_7bit: "0x4D",
          assembled: optional }      # only some BOM variants
```

The lint at `scripts/check_example_portability.py` reads this flag
and prints `NOTE` lines whenever an example's `chips:` list reaches
for a `assembled: optional` chip on its target SKU.  Customer code
that uses an optional chip MUST handle `alp_*_init` returning
`ALP_ERR_NOT_READY` gracefully (skip the demo, log a clear message,
fall back to a different code path) instead of crashing.

### Runtime: detecting which chips are populated

Two complementary mechanisms:

1. **`<alp/hw_info.h>`**.  `alp_hw_info_read()` reads the SoM
   manifest from the on-module 24C128 EEPROM (the wire layout is
   documented in [`docs/board-id.md`](board-id.md) and written by
   `scripts/program_eeprom.py`).  Production-test wrote
   the manifest; firmware checks `hw_info.som_hw_rev` +
   capability flags to know which chip set this unit shipped with.
2. **Probe-and-fall-back**.  Every chip driver's `_init()`
   ACK-probes the I2C bus.  If the chip isn't populated the
   driver returns `ALP_ERR_NOT_READY`; firmware branches off
   that.  This is the right mechanism for runtime discovery on
   boards that don't carry the SoM manifest.

The two mechanisms cooperate: `<alp/hw_info.h>` answers "what was
this unit *intended* to carry?", and the per-chip `_init()` probe
answers "is the chip *actually* responding right now?".  When they
agree, the firmware proceeds; when they disagree, that's a
production-test follow-up signal (likely a mis-strap or assembly
defect).

### When you'd add a new optional flag

If your board strips a chip the upstream preset declares populated,
the right approach is **per-app override in `board.yaml`** rather
than editing the preset:

```yaml
# my-app/board.yaml
som:
  sku: E1M-V2N101
  overrides:
    on_module:
      i2c_devices:
        brd_i2c:
          devices:
            - { chip: optiga_trust_m, assembled: false }
            # other devices inherit from the preset
```

The loader merges your overrides onto the preset before generating
the build config.  No SDK fork needed.

## I2C address collisions: the `broadcast_address` opt-out

`scripts/validate_metadata.py` rejects two I2C device entries on the
same bus that declare the same fixed address -- SoM
`on_module.i2c_devices.<bus>.devices[].address_7bit`, board
`i2c_devices[].address`, and board `audio.codecs[].i2c_address` are
each checked independently.  Two devices cannot physically answer the
same strap on the same bus; this caught two real prior defects,
[#1163](https://github.com/alplabai/alp-sdk/issues/1163) (TMP112 vs.
the DEEPX LPDDR buck, both at `0x48`) and
[#1659](https://github.com/alplabai/alp-sdk/issues/1659) (an INA236 vs.
the TAS2563 broadcast address, also `0x48`) -- see
[#1845](https://github.com/alplabai/alp-sdk/issues/1845).

The gate treats an entry as not-a-fixed-checkable-address, and skips
it, when:

- the address field is the literal `"TBD"` or `"configurable"`;
- `assembled: false` (DNI -- the footprint exists but is empty);
- **`broadcast_address: true`** -- the address is a real
  broadcast/global-call address the *part itself* defines, which
  multiple device entries legitimately share by design.

Worked example -- a stereo pair of TI TAS2563 amps whose metadata
entries record the part family's shared write-only global-call
address (`0x48`, see `metadata/chips/tas2563.yaml`), not a
per-part strap, so both entries answer the same address by design:

```yaml
i2c_devices:
  brd_i2c:
    devices:
      - { chip: tas2563, role: amp_left,  address_7bit: "0x48", broadcast_address: true }
      - { chip: tas2563, role: amp_right, address_7bit: "0x48", broadcast_address: true }
```

Without `broadcast_address: true` on both entries, the gate would
FAIL with:

```
on_module.i2c_devices.brd_i2c: tas2563/amp_left, tas2563/amp_right all
declare address_7bit=0x48 on the same bus -- two devices cannot share
a fixed I2C address (#1845); set broadcast_address: true only if this
is a real broadcast/global-call address
```

Only set `broadcast_address: true` when the datasheet documents the
shared address as a broadcast mechanism of the part.  Do NOT reach for
it to silence a real strap conflict between two unrelated devices --
that is the gate doing its job; fix the strap instead (or, if the real
strap genuinely isn't known yet, mark the address `"TBD"` with a
`notes:` / `doc:` comment explaining why -- never guess a value to
make the check pass).

