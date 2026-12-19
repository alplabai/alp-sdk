# Bench bring-up — E1M-AEN

Step-by-step procedure for bringing a freshly-assembled E1M-AEN
module up on the bench.  Assumes you have an `E1M-EVK` board
(or a pin-compatible custom board), a SWD debug probe (J-Link
or ST-Link), an external 5 V bench supply, and a USB-UART
adapter.

> Peer docs: [`bring-up-v2n.md`](bring-up-v2n.md),
> [`bring-up-v2n-m1.md`](bring-up-v2n-m1.md).  This guide covers the
> AEN family specifically (AEN301..801 plus AEN803, Alif Ensemble silicon).

## 0. Pre-flight

Inventory check before powering anything:

* Module populated (the **lead part** is the **E1M-AEN801 / Alif
  Ensemble E8** -- per [`E1M-AEN801.yaml`](../metadata/e1m_modules/E1M-AEN801.yaml)
  `on_module:`):
  - **Alif Ensemble E8** SoC (2x Cortex-A32 + 2x Cortex-M55
    (HP + HE) + Ethos-U85 + dual Ethos-U55).  The broader
    **E3..E8** family scales cores + NPU count + memory down from
    this; lower SKUs drop the A32 cluster and/or NPUs.
  - **24C128** EEPROM with the 128-byte Alp manifest at offset
    `0x0000`.
  - **CC3501E** Wi-Fi 6 + BLE coprocessor (TI SimpleLink).
  - **OPTIGA Trust M** secure element.
  - **RV-3028-C7** external RTC.
  - **TMP112** temperature sensor.
  - **DP83825** 10/100 Ethernet PHY (exact order code TBD, a
    single MAC; ET1 is E1M-X-only) -- see
    [`docs/soms/aen.md`](soms/aen.md).
* Board populated (**Alp E1M-EVK** carrier -- per
  [`metadata/boards/e1m-evk.yaml`](../metadata/boards/e1m-evk.yaml)
  `populated:`): E1M-edge passthroughs + the 5 V power input +
  JTAG/SWD header + USB-UART for console, plus the carrier's
  soldered parts: **TCAL9538** GPIO expander, **6x INA236** power
  monitors, **BMP581** barometer, **CAM_MUX_PI3WVR626** MIPI CSI
  2:1 camera mux, BMI323 + ICM-42670 IMUs, TAS2563 amps, PDM mics.
  (Carrier parts ride **I2C2** (`ALP_E1M_I2C0`) / the EVK headers, not
  the SoM's BRD_I2C trio -- see the bus table in §5.1.)

> **OSPI0 population is SKU-scoped, not a blanket "this batch" fact.**
> On the **E1M-AEN801** SKU both OSPI0 devices are DNI
> (`ospi_memories.ospi0.assembled: false` and `hyperram.assembled: false`
> in [`E1M-AEN801.yaml`](../metadata/e1m_modules/E1M-AEN801.yaml)), so
> boot **and** app storage on an AEN801 module run from on-die **MRAM
> only** (5.5 MB on `AE822FA0E5597LS0`). The **E1M-AEN803** SKU fits
> **both** external memories -- the `IS25WX256-JHLE` NOR on CS1 and the
> `S80KS5122GABHM02` HyperRAM on CS0, both `assembled: true` in
> [`E1M-AEN803.yaml`](../metadata/e1m_modules/E1M-AEN803.yaml) -- and on
> the **AEN803** bench module serial `2026W36-0002` the NOR answers a
> JEDEC ID read on OSPI0 **CS1** with `9d 5b 19 10` (ISSI, IS25WX256) at
> a 20 MHz test rate (`ser` is a **bitmask**: `0x00000002` selects CS1,
> not the index `1`). The same read at the driver's 100 MHz DT-derived
> default comes back `4e ad 8c 88` with `RISR=0x00000001` -- a sampling
> error, not silence -- so headroom above 20 MHz is unmeasured
> (alp-sdk#2041). This corrects an earlier version of this same
> paragraph, which had the chip-select mapping backwards (NOR on CS0,
> HyperRAM on CS1) -- a probe wired from that wording would aim a NOR
> opcode at CS0 and could misread a live NOR as dead. That CS1 result
> says nothing about the HyperRAM's own behaviour. The OSPI0 pinctrl
> gap this paragraph used to name as the blocker is **closed**
> (alp-sdk#2041, closed 2026-09-12):
> `zephyr/drivers/flash/flash_ospi_alif.c` now applies
> `pinctrl_apply_state(config->pcfg, PINCTRL_STATE_DEFAULT)` at the top
> of `ospi_alif_init()`, before the clock-enable, and
> `examples/aen/aen-ospi-regcheck`'s overlay now muxes the module's own
> 13-pad OSPI0 route (ports 0/2/6/12, all function 1, per
> [`alif-ospi.tsv`](../metadata/e1m_modules/aen/alif-ospi.tsv)) rather
> than the Alif DevKit's -- and that example's PASS banner no longer
> prints the stale "no part populated this batch" claim. The apply is
> bench-verified on two E1M-AEN803 modules (serial 2026W36-0001, serial 2026W36-0002): it is
> fail-closed and runs before the clock-enable, so the device reaching
> READY proves it returned 0. The pad-mux registers were **not** read
> back, though, so "pinctrl applied without error" is measured and "the
> pads carry the intended function" is not. **Keep MCUboot slots and
> any storage partition on MRAM regardless of SKU anyway** -- for a
> reason that outlived the pinctrl one: `flash_ospi_alif.c` registers
> a `flash_driver_api` (#915) with `read`/`read_jedec_id`/`sfdp_read`
> and, since #915, `write`/`erase` over an Octal-DDR mode switch (2-byte
> write granularity, 4 KiB erase alignment). The MRAM rule stands
> because the driver exposes no `page_layout`, so a partition cannot be
> laid over it yet.

## 1. First-power smoke test

1. Connect a current-limited bench supply (1 A limit) to V_IN.
2. Power on; watch the supply.  Steady-state current should be
   **~80..150 mA** with the SoC idle and the Ethos-U55 in clock-
   gated state.
3. Probe the on-module 3.3 V rail (V_3V3) at the test-point.
   Within spec: 3.30 V ±2 %.
4. Probe V_CORE (the M55 core rail, ~0.9 V on most AEN SKUs).
   Within spec: 0.90 V ±3 %.

If V_CORE is missing the Alif PMIC sequencer didn't release the
core rail.  Check the EN strap on the board first, then the
PMIC's `EVENT_00` status register over BRD_I2C.

## 2. SWD probe attach

> On the E1M EVK 2641-R3 the on-board RP2040 (`U55`, CMSIS-DAP) is the
> primary debug probe and J-Link is the optional alternative
> ([`aen-rp2040-debug-probe.md`](aen-rp2040-debug-probe.md)). The RP2040 path
> is not bench-verified and its attach steps are TBD; the J-Link steps below
> are the proven ones.

1. Wire the SWD probe to the board's debug header
   (SWDIO/SWCLK/nRST/GND).  Power the board (probe stays
   unpowered; standard 1.8/3.3 V level convention applies).
2. With the probe plugged in, attach with J-Link Commander. **Use the
   generic `Cortex-M55` device, _not_ the Alif part number**, for this
   attach — on a J-Link DLL older than V9.46 the part-specific device
   (`AE822FA0E5597LS0_M55_HE`) connect sequence fails post-boot ("Could
   not connect to the target device"); on V9.46+ it also connects, but
   the generic core device is the documented one for scanning the APs
   and finding the core directly regardless (BENCH-VERIFIED on the
   E1M-AEN801, 2026-06-15; see [`aen-bench-bringup.md`](aen-bench-bringup.md) §1):

   ```bash
   JLinkExe -device Cortex-M55 -if SWD -speed 4000 -nogui 1
   ```

   The SW-DP IDR (the debug-port identification register — a property of
   the ADIv5 SW-DP, **not** a core ID) reads **`0x4C013477`** on the E8
   (BENCH-VERIFIED). Note this is *not* `0x6BA02477`, the generic
   Cortex-M33 r0p1 SW-DPv2 default this repo carries as
   `GD32_SWD_GENERIC_CM33_R0P1_IDCODE` (never measured on a GD32; #1440,
   #1369) and separately the bench-measured V2N CM33 DAP value on this
   same rack — a wrong value on the E8 means wrong target or reversed
   SWD wiring.

   > pyocd works too (`pip install pyocd`; bootstrap does not install it),
   > but its `-t` target id depends on the installed
   > `alif_ensemble-cmsis-dfp` CMSIS-pack (do NOT assume an `alif_e8` id).

3. The attach enumerates the core and reads `CPUID`:
   **`0x411FD220`** (BENCH-VERIFIED) → ARM (impl `0x41`), Cortex-M55
   **r1p0**. (The earlier `0x410FD220` guess was r0p0 — wrong revision
   nibble; the silicon is r1p0.) J-Link also reports `Secure debug:
   enabled` and the full CoreSight ROM table (DWT/FPB/ITM/ETM/CTI).

   > A fresh, un-provisioned SoM finds **no core** here ("Could not find
   > core in CoreSight setup") — the SES holds the M55 until an app is
   > provisioned. If you see that, the board isn't broken: provision an
   > app first (see [`aen-provisioning.md`](aen-provisioning.md)), then
   > the debug-AP comes alive as above.

## 3. EEPROM manifest read

The 24C128 carries the 128-byte Alp manifest at offset
`0x0000`.  Read it back through the on-module **SoC I2C2** bus
(`P5_6 SCL_C` / `P5_7 SDA_C`, bridge/DNP-selected) -- **not**
BRD_I2C (see §5.1):

```bash
i2cdetect -y 1                 # confirm 0x50 ACKs (run `i2cdetect -l` first to
                               # map the index to I2C2 on your image)
i2cdump  -y 1 0x50 b            # full 128-byte hexdump
```

Cross-reference against
[`include/alp/hw_info.h`](../include/alp/hw_info.h):

* Bytes 0..3:    magic, little-endian uint32 `0x414C5048` (`ALPH`);
  wire bytes `0x48 0x50 0x4C 0x41` (`HPLA` in a hexdump)
* Bytes 4..7:    `schema_version` = `0x00000001` (little-endian uint32)
* Bytes 8..23:   family ASCII, NUL-padded (`aen`)
* Bytes 24..47:  SKU ASCII, NUL-padded (`E1M-AEN801`)
* Bytes 48..55:  hw_rev ASCII, NUL-padded (`r2`, E1M-AEN801's
  current `default_hw_rev`)
* Bytes 56..79:  serial number ASCII, NUL-padded
* Bytes 80..81:  `mfg_year` (uint16, little-endian, e.g. `2026`)
* Byte  82:      `mfg_month` (uint8, 1..12)
* Byte  83:      `mfg_day` (uint8, 1..31)
* Bytes 84..123: reserved (zero)
* Bytes 124..127: CRC32 (little-endian) over bytes 0..123

If the manifest is unprogrammed, run
[`scripts/program_eeprom.py`](../scripts/program_eeprom.py)
against a `board.yaml` declaring the SKU (the script resolves the
SoM preset at `metadata/e1m_modules/<SKU>.yaml` automatically).

## 4. Console + first boot

1. Wire USB-UART to UART0 on the board (silkscreen
   `USB_UART_TXD` / `_RXD`).  Standard 115200 8N1.
2. Open a terminal (minicom, screen, picocom).
3. Power-cycle the board.  Expect the boot ROM banner on the
   UART within ~200 ms:

   ```
   AlifSemi BootROM v1.x.y
   Stage1 ...
   ```

   No boot ROM output usually means: wrong UART selected (TX/RX
   swapped), wrong baud, or the PMIC didn't release the core.

4. An Alp-Lab-provisioned module ships with a dev-signed **MCUboot**
   (the SES-launched ATOC) plus a **self-test** image in slot0, so it
   boots that on power-up and the M55 core is already released — SWD
   attach works directly. A plain **non-sysbuild** `west flash` also
   REFUSES here (#2262: the resident factory MCUboot ATOC entry is
   foreign to any build's own section) — that door is for bare/recovered
   modules only. (A *bare* module sourced outside Alp Lab, or one whose
   ATOC was wiped, reports `No ATOC` and the core stays gated until you
   provision MCUboot over the SE-UART — see
   [`aen-provisioning.md`](aen-provisioning.md).)

   To take a **pre-provisioned** module over with your own image, use a
   plain J-Link `loadbin` straight to slot0 instead (Option B,
   `docs/aen-provisioning.md` §0.5) — the sysbuild + `west flash` recipe
   below REFUSES on every module, bare or pre-provisioned, since
   alp-sdk#2274, so it is shown here only as the build step that
   produces the signed artefact Option B flashes:

   ```bash
   # writes examples/peripheral-io/gpio-button-led/generated/alp.conf, which west reads below (#866)
   python3 scripts/gen_example_alp_conf.py examples/peripheral-io/gpio-button-led
   west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
       examples/peripheral-io/gpio-button-led \
       --sysbuild -- -Dgpio-button-led_EXTRA_CONF_FILE=generated/alp.conf -DSB_CONF_FILE=$PWD/zephyr/sysbuild/aen/sysbuild.conf \
       -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="$PWD/keys/mcuboot_shared_dev_ecdsa_p256.pem"
   west flash    # REFUSES (alp-sdk#2274) -- see docs/aen-provisioning.md §0.5.
   ```

   On a bare/wiped/re-keyed module, provision MCUboot with SETOOLS first
   (the provisioning section in `zephyr/sysbuild/aen/README.md`), then
   flash the app the same Option B way. Option B writes the app only;
   without a resident MCUboot the module will not boot (recoverable via
   SETOOLS re-provisioning).

   One-liner alternative (manifest-driven -- `tan` builds every slice
   declared in the example's `board.yaml`, then flashes them in
   `boot_order:`; see [cli.md](cli.md)):

   ```bash
   tan build --project examples/peripheral-io/gpio-button-led && tan flash examples/peripheral-io/gpio-button-led
   ```

   Expected output on the UART: the
   `[gpio] init button=BOARD_PIN_ENCODER_SW, led=BOARD_PIN_LED_RED` banner
   from the SDK's first-build tutorial.

## 5. Peripheral sanity checks

Run these in order; each one exercises a different on-module
or on-board subsystem.

### 5.1 On-module I2C: EEPROM (I2C2) vs BRD_I2C (I2C0) housekeeping

**Two separate buses -- don't assume a single shared bus.** The
EEPROM manifest is bridge/DNP-selected onto its own **SoC I2C2**
(`P5_6 SCL_C` / `P5_7 SDA_C`); the EVK carrier's sensor + IO-expander
+ INA236 parts share that same **I2C2** bus (`metadata/boards/e1m-evk.yaml`
`buses:` `E1M_I2C0` -> `EVK_I2C_BUS_SENSORS`). The on-module housekeeping
trio (OPTIGA / RTC / TMP112) is on the separate, shared **BRD_I2C**
(**SoC I2C0, function C**, `P7_0` SDA / `P7_1` SCL).

> **Corrected 2026-08-30 (#1848).** This used to say BRD_I2C was
> "**LPI2C0**, `P7_4`/`P7_5`" -- wrong on both halves. The netlist puts
> `BRD_I2C_SCL` on ball B3 = **`P7_1`** and `BRD_I2C_SDA` on ball B8 =
> **`P7_0`**; the datasheet's LPI2C0 pads are `P7_4`/`P7_5`, which carry
> different nets on this module. `ADTS0013` v1.2 Table 3-16 gives
> `P7_0`/`P7_1` the alternate function `I2C0_SDA_C`/`I2C0_SCL_C`, confirmed
> a second time in the per-pin alternate-function grid -- **not**
> undocumented, and **not** LPI2C0. I2C0 is master-or-slave capable (HWRM
> section 15.4.1), unlike LPI2C0, so the M55 can master BRD_I2C directly;
> "the M55 reaches it via SE services" was never true either -- the
> pinned hal_alif SE services expose no I2C service at all.
>
> **Bench-settled 2026-09-05 on 2626-R2 silicon.** This paragraph used to
> say the bus needed `R93`/`R94` stuffed before it could be mastered. It does
> not: it works on the SoC pad's **internal pull-up alone**, with the RTC
> ACKing at `0x52` (oscillator proven running) and the TMP112 fingerprinting
> correctly, every non-response a clean `-EIO` NACK and zero `-ETIMEDOUT` /
> `User Abort`. `R93`/`R94` stay DNP by design -- BRD_I2C is **isolated** from
> the I2C2/EEPROM segment, and the EEPROM is not on it. See
> [`docs/soms/aen.md`](soms/aen.md) "On-module housekeeping I2C (BRD_I2C)" for
> the customer-facing writeup, its limitations (no `VBACKUP` supply, so no
> timekeeping across a power cycle; `RTC_CLKOUT` carrier-only), and the
> TMP112 design address: `0x40`, not the earlier-declared `0x48`, which was a
> metadata error (alp-sdk#1978). #1814's blocker is cleared: `rv3028c7` is
> reachable.
>
> Unrelated but corrected in the same pass: `LPI2C1` **is** master-capable
> (HWRM: "Two Low-Power I2C modules (LPI2C0 slave-only and LPI2C1
> master-only) in the RTSS-HE"), so the RTSS-HE is not slave-only on I2C
> in general.

`alp_i2c_open()` reaches BRD_I2C at portable bus **2**
(`aen-secure-element-sign`'s own board overlay aliases `alp-i2c2 = &i2c0`
-- bus 0 and 1 are already the E1M edge I2C buses, so BRD_I2C could not
reuse either without silently repointing other examples at a bus carrying
a secure element). **Do not blind-scan it**: OPTIGA Trust M lives on it at
`0x30`, and a scan is a real bus transaction against a secure element, not
a free operation -- probe known addresses only. Scan **I2C2** freely from
a built `i2c-scanner` example or via the console.

The BRD_I2C routing above is **R2-sourced** (E1M-AEN-2626-R2 netlist +
`ADTS0013`) and is now **bench-verified on an R2 unit** (2026-09-05). It does
**not** describe r1 modules: there the RTC and TMP112 sit on LPI2C0
(`P7_4`/`P7_5`) with nothing on `P7_0`/`P7_1`, which is what an r1 probe of
this bus actually measured.

| Slave | 7-bit addr | What | Bus | Where |
|-------|------------|------|-----|-------|
| 24C128 | `0x50` | EEPROM (manifest) | I2C2 | SoM |
| OPTIGA TM | `0x30` | Secure element | BRD_I2C (I2C0) | SoM — **DNI on this bench batch** |
| RV-3028-C7 | `0x52` | RTC | BRD_I2C (I2C0) | SoM |
| TMP112 | `0x40` | Thermometer -- design address for the fitted TMP112DIDPWR (X2SON-5, ADD0->GND per SBOS473L Table 7-4); the earlier-declared `0x48` was a metadata error, corrected under alp-sdk#1978 | BRD_I2C (I2C0) | SoM |
| TCAL9538 | `0x73` | GPIO expander (U35 main) | I2C2 | EVK carrier |
| TCAL9538 | `0x71` | GPIO expander (U37, PCIe -- NOT ASSEMBLED, alp-sdk#1974) | I2C2 | EVK carrier |
| INA236 | `0x40`..`0x42`, `0x49`..`0x4B` | Power monitor (6x) | I2C2 | EVK carrier |
| BMP581 | `0x47` | Barometer | I2C2 | EVK carrier |
| 24C128 | `0x58` | SAME EEPROM as above, second device-select header (`1010` -> 0x50, `1011` -> 0x58, same A2/A1/A0 straps) -- not a second chip | I2C2 | SoM (alp-sdk#1976) |

> **CORRECTED 2026-09-05 (alp-sdk#1974):** U35 main is `0x73` (A1=1, A0=1),
> not `0x72` as this table said when first written -- the maintainer's EVK
> I2C schedule gives `1110011 = 0x73`, and 2 of 2 boards answer there and
> are silent at `0x72`.
>
> Two address caveats when reading a scan of I2C2:
>
> * **`0x48` on I2C2 is not the TMP112.** The TMP112 above is on BRD_I2C,
>   which this scan cannot reach. On **PRE-RESPIN** carriers `0x48` on I2C2
>   is U32 INA236B (+V_CAM0 rail), re-strapped to `0x4B` from the next batch
>   (`metadata/boards/e1m-evk.yaml:316-317`). On **POST-RESPIN** carriers,
>   `0x48` is the TAS2563 GLOBAL/broadcast address — every fitted TAS2563
>   answers there in addition to its own unit address (`0x4D`/`0x4E`), so an
>   I2C census will always list `0x48` here; it is not an unidentified device
>   (`metadata/boards/e1m-evk.yaml:303`, alp-sdk#1976).
> * **U35 answers at `0x20`, not `0x73`,** when it is assembled as the
>   TCA6408ARSVR alternative (R112 fitted, R145 DNP) — register-compatible,
>   so `chips/tcal9538` drives it unchanged (`metadata/boards/e1m-evk.yaml:297-298`).

> **The OPTIGA Trust M (`0x30`) is not populated**, and that is
> *expected*, not a fault. OPTIGA is in the E1M-AEN801 SoM design
> (`on_module`); the absence is a population fact that holds across
> **both** AEN SKUs on the bench -- `optiga_trust_m` is `assembled:
> false` in both `metadata/e1m_modules/E1M-AEN801.yaml:123` and
> `metadata/e1m_modules/E1M-AEN803.yaml:129` (unlike OSPI0 in §0, this
> population fact is not SKU-differentiated). Skip §5.2 on these boards.
> Note the evidence is the population record, **not** a scan miss --
> OPTIGA sits on BRD_I2C, a working bus as of the 2026-09-05 R2 run (§5.1)
> that is deliberately not blind-scanned here regardless (a scan is a real transaction against a
> secure element); the driver's targeted `optiga_trust_m_init` probe is the
> evidence to trust instead.

A missing slave that's *expected* is a real fault.  The on-module
set is authoritative in
[`E1M-AEN801.yaml`](../metadata/e1m_modules/E1M-AEN801.yaml)'s
`on_module.i2c_devices:` block (same shape V2N/V2M use -- see
`brd_i2c:` for the trio, `e1m_i2c0:` for the EEPROM); the
carrier-side parts are authoritative in
[`metadata/boards/e1m-evk.yaml`](../metadata/boards/e1m-evk.yaml)'s
`populated:` block, where individual parts can be flipped off for
DNI variants.

### 5.2 OPTIGA Trust M sanity

> **N/A on the current bench batch** — OPTIGA is DNI here (§5.1). Run this on an
> OPTIGA-populated SoM; the example below build-verifies regardless.

The AEN secure-element example
([`examples/aen/aen-secure-element-sign`](../examples/aen/aen-secure-element-sign))
exercises the OPTIGA Trust M over the portable `<alp/*>` API on
BRD_I2C.  (It is the AEN sibling of the V2N variant -- identical
`src/`; the AEN `board.yaml` targets `m55_he`, whose own overlay wires
BRD_I2C to portable bus 2.)

```bash
# writes examples/aen/aen-secure-element-sign/generated/alp.conf, which west reads below (#866)
python3 scripts/gen_example_alp_conf.py examples/aen/aen-secure-element-sign
west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he examples/aen/aen-secure-element-sign -- -DEXTRA_CONF_FILE=generated/alp.conf
west flash
```

Expect an I2C_STATE probe result on the console.  On an OPTIGA-populated
SoM the current driver then reports `ALP_ERR_NOSUPPORT` for product-info
and raw-APDU calls; a future Infineon host-library integration owns the
read/sign path.  On the current bench batch the example reports
`RESULT SKIP` if BRD_I2C fails to open, or if BRD_I2C opens but the OPTIGA
is DNI and the probe returns `ALP_ERR_NOT_READY`.

### 5.3 Ethernet PHY link

Connect a 1 Gb link partner to the board's RJ45.  Reset the
module and check link-up via the DP83825's MDIO registers
(exact order code TBD -- `metadata/chips/dp83825.yaml`):

```c
uint16_t bmsr = 0;
mdio_read(0x01, &bmsr);    // PHYAD usually 0x01 on AEN
// bit 2 = link up; bit 5 = autoneg complete
```

100/full-duplex on real silicon should come up within ~500 ms
of cable insert.

### 5.4 Camera + display

These are optional and SKU-/carrier-dependent.  The E1M-EVK
carries a `CAM_MUX_PI3WVR626` MIPI CSI 2:1 mux (selected via
`EVK_PIN_CAM_MUX_SEL`); its truth table and the Raspberry Pi
connector (J5, input A) wiring are in
[`boards/e1m-evk.md`](boards/e1m-evk.md), which also shows the
`e1m_evk_rpi_csi` shield build for a Raspberry Pi camera module.


**Bench-settled 2026-09-05** on an **R2** module (`E1M-AEN801` 2626-R2, Flow A,
cold-cycle proven), `i2c0` at 100 kHz: **BRD_I2C works on the SoC's internal
pull-up alone.**

| Address | Part | Result |
|---|---|---|
| `0x52` | RV-3028-C7 | ACK; ID reg `0x28` = `0x44` (HID nibble `0x4` matches; VID nibble is production-line, not identity, per RV-3028-C7 Application Manual Rev. 1.4 §3.14); seconds `0x01` -> `0x02` (oscillator running) |
| `0x40` | TMP112 | ACK; `CONFIG` `0x60a0` / `T_LOW` `0x4b00` / `T_HIGH` `0x5000` = datasheet defaults; 28.062 °C |
| `0x30` | OPTIGA Trust M | no answer -- DNP on this batch, the expected negative control |

Every non-response was a clean `rc=-5` (`-EIO`) NACK: **zero `-ETIMEDOUT`,
zero `User Abort on i2c@49010000`**. That distinction is the diagnostic --
a NACK means the pads reach the wire and nobody answered; a timeout plus
`User Abort` means the pinctrl is wrong.

> **The earlier 2026-08-31 verdict on this bus is withdrawn.** That run --
> pads High-Z giving `rc=-116` (`-ETIMEDOUT`) + `User Abort`, an internal
> pull-up clearing the abort but nothing ACKing (`rc=-5`) -- was measured on
> the **r1** module (serial `2617-0001`), where the RTC and TMP112 are on
> LPI2C0 (`P7_4`/`P7_5`) and **nothing is connected to `P7_0`/`P7_1`**. It
> characterised two floating pins, so its conclusions ("no usable pull-up",
> "the pads must be open-drain", "not usable as built, needs `R93`/`R94`
> stuffed") do not carry to R2. The measurement was real; the inference was
> about the wrong revision.

Full customer-facing writeup, including the RTC alarm path
(`/INT` -> `P15_0` -> LPGPIO bit 0 -> IRQ 171) and the limitations that bite:
[`docs/soms/aen.md`](soms/aen.md) "On-module housekeeping I2C (BRD_I2C)".

## 6. Bench-day bring-up runbook (first physical SoM)

When the first physical AEN SoM lands on the bench, run this
ordered checklist top-to-bottom.  Each step is a hard gate: do
**not** advance until the prior one passes.  §1..§5 above carry
the detailed wiring + register tables -- this section is the
one-page sequence that ties them together, plus the three steps
(mailbox controller, Ethos-U, model load) that bring-up adds on
top of the per-subsystem checks.

> Board target: **the first SoM to arrive is the E1M-AEN801 (E8).**
> AEN701 (E7) is deprioritised and may never be produced -- AEN801
> supersedes it (it adds the Ethos-U85 on top of the U55 pair), so
> bench bring-up centres on the **E8** part.  E8 is fully supported on
> **alp-sdk's own upstream Zephyr base (v4.5.0)** -- no fork needed,
> backed by the `hal_alif` module pinned in our `west.yml`.
>
> The **primary target is the Alp-Lab carrier board**, now authored +
> build-verified in-repo (`boards/alp/e1m_aen801_m55_{he,hp}`):
> **`alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he`** (M55-HE) /
> **`…/rtss_hp`** (M55-HP).  It carries the carrier-accurate E1M-EVK
> peripheral wiring (console on UART5, the MRAM MCUboot partition map,
> the alp-sdk Alif drivers) and is what the commands below use.  It is
> build-verified and bench-validated (2026-06-15) for a Zephyr image — the GPIO-button-led example (§4) boots and runs on real E1M-AEN801 silicon. See [`aen-bench-bringup.md`](aen-bench-bringup.md) for the full validation matrix.
>
> **Upstream known-good fallback:** `boards/alif/ensemble_e8_dk` ships
> the exact part, so `ensemble_e8_dk/ae822fa0e5597ls0/rtss_{he,hp}` is a
> guaranteed-buildable reference target -- use it to prove the
> toolchain + silicon before switching to the carrier board.  (Alif's
> own `sdk-alif` / `zephyr_alif` fork -- board `alif_e8_dk` -- and the
> CMSIS-Pack DFP (`alif_ensemble-cmsis-dfp`, device `AE822FA0E5597`)
> are opt-in alternatives; the A32 Linux boot chain (reworked E1M-AEN803
> only) is `docs/aen-a32-linux.md`; Yocto/A32 is intended to ride
> `meta-alif-ensemble`, but that path does not build today -- there is
> no `scarthgap` branch, no `devkit-e8.conf` on the one branch that
> exists, and the layer is Yocto-series-incompatible with this repo's
> Scarthgap baseline regardless (issues #1967 / #1968 / #1971 / #1982;
> see `meta-alp-sdk/README.md`'s "Alif Ensemble E8" section and #264
> for the rebuild).  Note E7 is not in upstream Zephyr v4.4 at all --
> only e4/e6/e8/e1c -- another reason E8 leads.)
>
> Per-core builds use plain `west build -b <target> <app>`.
> (`tan build --project <app>` is the multi-core planner/executor: it fans a
> board.yaml out into per-core slices using
> the SoM-preset board string, which resolves to the
> `alp_e1m_aen801_m55_{he,hp}` carrier board -- **prefer it** once the
> carrier board boots, as it builds both M55 cores from the example's
> board.yaml with the EVK's actual routing.)

0. **Current-limited power-on + rail check.**  Bench supply at a
   **1 A** limit on V_IN (§1).  Power on, watch steady-state
   current settle to **~80..150 mA**, then probe V_3V3
   (3.30 V ±2 %) and V_CORE (~0.90 V ±3 %).  A current trip or a
   missing rail stops here -- see §1's PMIC-sequencer note.

1. **SWD/J-Link attach + CPUID read.**  Wire the probe (§2),
   then (use the **generic `Cortex-M55` device**, not the Alif part
   number, for this attach/RAM-run flow — on a J-Link DLL older than
   V9.46 the part-specific device connect fails post-boot; V9.46+ also
   connects, but the generic profile stays the documented device here
   regardless — see [`aen-bench-bringup.md`](aen-bench-bringup.md) §1):

   ```bash
   JLinkExe -device Cortex-M55 -if SWD -speed 4000 -nogui 1
   ```

   SW-DP IDR (debug-port ID, **not** a core ID) reads **`0x4C013477`**
   and `CPUID` reads **`0x411FD220`** (Cortex-M55 **r1p0**) — both
   BENCH-VERIFIED on the E1M-AEN801 (2026-06-15).  Wrong values =
   wrong target or reversed SWD wiring.  **Finds no core on a fresh
   un-provisioned SoM** (SES holds the M55) — provision first, see
   [`aen-provisioning.md`](aen-provisioning.md).  pyocd works too
   (`pip install pyocd`), but its `-t` id depends on the installed `alif_ensemble-cmsis-dfp` pack.

2. **UART console capture.**  Wire USB-UART to UART0
   (`USB_UART_TXD`/`_RXD`), 115200 8N1, open a terminal and
   **log to a file** -- the boot ROM banner is the first thing
   you want captured.  Power-cycle; expect the
   `AlifSemi BootROM v1.x.y` banner within ~200 ms (§4).

3. **EEPROM read over I2C2 (`P5_6`/`P5_7`), not BRD_I2C.**  Confirm the
   24C128 ACKs at `0x50` and dump the 128-byte Alp manifest (§3):

   ```bash
   i2cdetect -y 1                 # 0x50 must ACK (run `i2cdetect -l` first to map
                                  # the index to I2C2 on your image)
   i2cdump  -y 1 0x50 b           # full manifest hexdump
   ```

   Cross-check the magic/SKU/CRC fields against
   [`include/alp/hw_info.h`](../include/alp/hw_info.h).  An
   unprogrammed manifest is fine on a fresh assembly -- program it
   in §7 -- but a *non-ACKing* EEPROM is a wiring/pull-up fault.

4. **CC3501E PING / GET_VERSION.**  Bring the on-module Wi-Fi/BLE
   coprocessor to life over the inter-chip SPI1 bus.  The full
   host-side driver ships in-tree: `cc3501e_init()` from
   `<alp/chips/cc3501e.h>` (`chips/cc3501e/`) issues
   `PING` (opcode `0x00`) then `GET_VERSION` (opcode `0x01`)
   over the bridge dispatch and refuses a protocol-major
   mismatch; the runnable `cc3501e_bridge_bringup()` helper is
   in `examples/aen/aen-cc3501e-bringup/`, and the
   `alp companion` console verbs exercise the link
   interactively.

   * `PING` must return `RESP_OK` with empty data -- the liveness
     signal.
   * `GET_VERSION` must return the firmware's wire-protocol
     version; cross-check it against
     `cc3501e-bridge-firmware:prebuilt/CHANGELOG.md`.
     Modules ship factory-flashed with the latest CC3501E
     firmware (v0.9.0 as of this writing).

   No `RESP_OK` usually means the CC3501E hasn't been flashed yet
   (`helper_firmware[].firmware_path` is still TBD in the SKU
   preset) or the SPI1 CS/IRQ wiring is off.

5. **Flash a Zephyr smoke image.**  Take the module over from its
   shipped self-test with the SDK's first-build example (§4).  To prove
   the toolchain + silicon first, build the upstream DevKit fallback
   (`ensemble_e8_dk/ae822fa0e5597ls0/rtss_he`); then switch to the
   carrier board for the carrier-accurate routing:

   ```bash
   # writes examples/peripheral-io/gpio-button-led/generated/alp.conf, which west reads below (#866)
   python3 scripts/gen_example_alp_conf.py examples/peripheral-io/gpio-button-led
   west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he examples/peripheral-io/gpio-button-led -- -DEXTRA_CONF_FILE=generated/alp.conf
   west flash
   ```

   Expect the
   `[gpio] init button=BOARD_PIN_ENCODER_SW, led=BOARD_PIN_LED_RED`
   banner on the console.  This proves the toolchain, the board
   file, and `west flash` end-to-end before anything harder.

6. **Validate the MHUv2 doorbell round-trip with the real driver.**
   The mailbox controller is **no longer TBD**.  The inter-core IP
   is the **ARM MHUv2** (confirmed via the alifsemi/zephyr_alif
   fork DTS, corroborated by the Alif Linux BSP: `meta-alif-ensemble`
   + `linux_alif` wire `apss-mhu` -> `mhuv2.cfg`).  alp-sdk now ships
   a Zephyr MBOX-class driver for it under the **distinct** compatible
   `alif,mhuv2-mbox`
   ([`zephyr/drivers/mbox/mbox_alif_mhuv2.c`](../zephyr/drivers/mbox/mbox_alif_mhuv2.c),
   binding
   [`zephyr/dts/bindings/mbox/alif,mhuv2-mbox.yaml`](../zephyr/dts/bindings/mbox/alif,mhuv2-mbox.yaml)).
   The AEN presets now set `mailbox.controller: alif_mhuv2`, and the M55-HE/HP
   overlays wire ipc0's `mboxes` to the non-secure MHU-1 sender/receiver pair
   used by the dual-M55 RPMsg path (`0x400B0000` TX, `0x400A0000` RX, IRQ 43).

   > **Bench status:** the E1M-AEN801 bench validated this MBOX driver with a
   > dual-M55 OpenAMP RPMsg ping/pong on 2026-06-19 (#225): HP bound and received
   > 16/16 pongs; HE bound and received 16/16 pings.  A32<->M55 Linux remoteproc
   > overlays are a separate endpoint-specific path.

   To revalidate the doorbell round-trip with the multicore example:

   This round-trip spans **HE↔HP**, so build both core images: the
   HE side here, and the peer HP image against
   `alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp`.

   ```bash
   # writes examples/multicore/mproc-mailbox/peer/generated/alp.conf, which west reads below (#866)
   python3 scripts/gen_example_alp_conf.py examples/multicore/mproc-mailbox/peer
   west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he examples/multicore/mproc-mailbox/peer -- -DEXTRA_CONF_FILE=generated/alp.conf
   # peer image: -b alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp examples/multicore/mproc-mailbox
   west flash
   ```

   The HE↔HP round-trip on MBOX channel 0 must echo a 32-byte
   message.  If it fails, cross-check the MHUv2 frame base addresses and IRQ
   numbers in the overlay against the Alif Ensemble DTS before assuming a driver
   bug.

7. **Ethos-U sanity.**  Confirm the NPU is visible to the runtime
   before loading any model.  On the M55 side the Ethos-U55 is
   driven in-process by the TFLM + Ethos-U driver, so the sanity
   check is a built example that opens the NPU dispatcher and
   reports the detected variant:

   ```bash
   # writes examples/aen/edgeai-vision-aen/generated/alp.conf, which west reads below (#866)
   python3 scripts/gen_example_alp_conf.py examples/aen/edgeai-vision-aen
   west build -b alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp examples/aen/edgeai-vision-aen -- -DEXTRA_CONF_FILE=generated/alp.conf
   west flash
   ```

   Expect the console to report the Ethos-U variant the SKU
   carries (`u85` primary + dual `u55` on AEN801 -- the primary is
   the preset's `ethos_u_variant`; the full set is derived from the
   SoC JSON `npus[]`).  A variant mismatch means the board DTS NPU
   node disagrees with the SoC JSON `npus[]`.

8. **Load a host-pre-compiled `.alpmodel` + Vela walkthrough.**
   Final gate: prove the end-to-end model path.

   1. On the **host**, compile + package the model(s) declared in
      `board.yaml` `models:` into `.alpmodel` packages (the
      backends, including Ethos-U / Vela, are derived from
      `som.sku`):

      ```bash
      tan model build --board board.yaml   # emits build/models/<name>.alpmodel
      ```

   2. Bundle the `.alpmodel` with the app image, flash, and run
      the inference example.  The runtime loads the package,
      picks the `vela_tflite` blob matching the on-die Ethos-U
      `accel_config` (`ethos-u85-256` / `ethos-u55-256` on
      AEN801), and runs the first inference on the NPU.

   3. Confirm the prediction matches the reference output within
      floating-point tolerance, driven from the M55 side.

   If the `.alpmodel` has no Ethos-U blob the loader falls back to
   the CPU path -- correct behaviour, but it means the Vela target
   in your model-compile config didn't match this SoM's NPU.

Once §6's steps 0..8 all pass, the SoM is bench-validated; move
to §7 to write the production manifest.

## 7. Going to production

Once §6's runbook passes:

1. Use [`scripts/program_eeprom.py`](../scripts/program_eeprom.py)
   to write the production manifest (real serial, real mfg
   date, real SKU).  This is the SoM's identity; the E1M EVK's
   separate, carrier-side BOARD_ID divider path is documented in
   [`metadata/boards/e1m-evk.yaml`](../metadata/boards/e1m-evk.yaml)'s
   `board_id:` block (not `docs/board-id.md`, which is EEPROM-only
   and explicitly out of scope for the carrier path).
2. Sign the application image with MCUboot via
   [`zephyr/sysbuild/aen/sysbuild.conf`](../zephyr/sysbuild/aen/sysbuild.conf).
   Dev key under [`keys/`](../keys/); production key never
   leaves OPTIGA Trust M secure NVM.
3. Flash the signed image with `west flash`; the AEN family's
   MRAM map has no secondary/scratch slot at all (see
   [ADR-0006](adr/0006-secure-boot-secure-ota.md)'s 2026-08-25
   amendment), so there is nothing to revert to and OTA stays
   deferred until a slot budget is found.

   On the E1M-AEN boards, `west flash` on a sysbuild (MCUboot) build
   refuses (alp-sdk#2274): the `alif_flash` runner cannot stage both
   domains' ATOC entries in one burn. Use `docs/aen-provisioning.md`
   §0.5 (Option B for a module whose MCUboot is already provisioned;
   the SETOOLS MCUboot provisioning in `zephyr/sysbuild/aen/README.md`
   otherwise). Option B writes the app only; without a resident
   MCUboot the module will not boot (recoverable via SETOOLS
   re-provisioning).

## 8. Troubleshooting

* **Boot ROM banner but then silence** -- usually a signed-
  image-rejected scenario.  Re-flash with the dev key or check
  the MCUboot trailer.
* **`i2cdetect` returns no slaves at all** -- I2C2 pull-ups
  missing or wrong voltage (I2C2 is the bus the recommended scan in
  §5.1 reaches; don't blind-scan BRD_I2C instead -- see §5.1's OPTIGA
  caveat).  Standard Alp boards pull to 1.8 V; some custom boards use
  3.3 V (re-strap the SoC side accordingly).
* **PHY won't link** -- the DP83825 requires its 25 MHz REFCLK
  before the strap latches.  Check `OSC_25M` on the board
  with a scope; the PHY won't link if the clock is missing at
  PHY-reset-release.

More patterns in [`docs/troubleshooting.md`](troubleshooting.md);
open a [GitHub issue](https://github.com/alplabai/alp-sdk/issues) for
anything not covered here.

## See also

- [`docs/soms/aen.md`](soms/aen.md) -- AEN one-pager.
- [`docs/getting-started.md`](getting-started.md) -- first-build
  walkthrough (the `gpio-button-led` example is what this
  bring-up flashes in §4).
- [`docs/os-support-matrix.md`](os-support-matrix.md) -- which SDK
  surfaces have real AEN backends versus fallback/stub coverage.
