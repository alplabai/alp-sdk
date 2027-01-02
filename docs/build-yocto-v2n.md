# Building & deploying the V2N Linux image (Yocto)

How a customer builds and deploys the **kernel + root filesystem** for
the E1M-V2N101 / E1M-V2N102 / E1M-V2N103 SoM on the E1M-X-EVK (or a pin-compatible
custom carrier).  The build itself is the `bitbake-layers` flow in
[`../meta-alp-sdk/README.md`](../meta-alp-sdk/README.md); this page adds
the V2N-specific BSP, deploy, and on-board verification detail.

> **Bootloader is production-flashed by Alp.** Every SoM ships with BL2
> (alp LPDDR4X DDR init) + FIP already on the on-module xSPI, so it
> reaches U-Boot on first power-on. Your normal flow **never rebuilds
> the bootloader** — you build only kernel+rootfs below. Bootloader
> rebuild/recovery lives in `alp-sdk-internal` (see
> [`e1m-x-v2n-sdk-integration.md`](e1m-x-v2n-sdk-integration.md)).
>
> **The firmware pack is per memory tier, not shared across a family.**
> `E1M-V2N101` / `E1M-V2M101` and `E1M-V2N103` / `E1M-V2M103` populate the
> same 4 GB LPDDR4 part and use the same BL2 DDR param
> (`L4X.R2W32X16D8S32.ADEE`) plus a 4 GB U-Boot `CONFIG_SYS_SDRAM_SIZE` /
> control-DT memory node; `E1M-V2N102` / `E1M-V2M102` (8 GB) keep the
> family-default `L4X.R2W32X16D16S32.ADEE`. Selected automatically by
> `MACHINE` in `meta-alp-sdk/recipes-bsp/{trusted-firmware-a,u-boot}/*_%.bbappend`.
> This only matters if you rebuild the bootloader yourself
> (`alp-sdk-internal` flow above); the on-module xSPI you receive already
> carries the right one for your SoM. A V2x101 module flashed with an older
> image trained its DDR as 8 GB and needs BL2 + FIP reflashed.

## 1. Prerequisites

- Linux host (or WSL2 Ubuntu 22.04), ~60 GB free, 8+ GB RAM.
- The usual Yocto host deps
  (`gawk wget git diffstat unzip build-essential chrpath cpio …`).
- **The Renesas RZ/V2N AI SDK BSP** (license-gated) — **AI SDK
  v8.00 (linux-renesas 6.1.141-cip43, the same kernel as v6.30)**.  Fetch
  the **Source Code** package (not the main AI SDK package `RTK0EF0189F08000SJ.zip`, which carries
  the toolchain, DRP-AI Translator i8 and EVK images; use the file name on
  your Renesas download page) from your Renesas account and
  extract it; it carries `meta-renesas` + `meta-rz-features/*`.  alp-sdk
  does **not** redistribute it.

## 2. Assemble the layers

Follow [`../meta-alp-sdk/README.md`](../meta-alp-sdk/README.md): extract
the Source Code package's recipe tarball, `source oe-init-build-env`,
then `bitbake-layers add-layer` the Renesas feature sublayers +
`meta-alp-sdk` (and `meta-deepx-m1` for V2N-M1).  `meta-renesas` comes
from the extracted BSP, not a public clone.

With `meta-deepx-m1`, do not put the build folder below `/var` or `/opt`: the
layer's `dx-rt` recipe does not remove the files that `dx-rt` installs under
the build path there, so they stay in its package, and the build can stop at
the package check (`do_package_qa`). This was seen with a build folder below
`/var/tmp` (`empty-dirs` error); other folders below `/var` and `/opt` were
not tried.

## 3. Build

```bash
MACHINE=e1m-v2n101-a55 bitbake alp-image-edge
# (V2N102: MACHINE=e1m-v2n102-a55;  V2N103: e1m-v2n103-a55;
#  V2N-M1: e1m-v2m101-a55 / e1m-v2m102-a55 / e1m-v2m103-a55;
#  N48 (security option) twins: e1m-v2n104..106-a55 / e1m-v2m104..106-a55)
```

Each `e1m-*` machine conf defaults `ALP_SDK_SOC ?= "ALP_SOC_..."` (V2N and
V2N-M1: `ALP_SOC_RENESAS_RZV2N_N44`), so the plain-`bitbake` flow above still
builds libalp_sdk with the right SoC capability profile
(`ALP_SOC_REF_STR`, `ALP_HAS()`, the UIO/MHU rpc backend). A build plan's
generated `local.conf` sets the same variable with `?=` and wins.

`<alp/dsp.h>` runs on the SDK's portable C by default.  To run it on CMSIS-DSP
(Neon on the A55), configure a plain CMake build with `-DALP_OS=yocto
-DALP_SDK_BUILD_SHARED=ON -DALP_HAS_CMSIS_DSP=ON
-DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree> -DCMAKE_BUILD_TYPE=RelWithDebInfo`.
The last option is there for its `-O2`: plain CMake sets no optimisation level by
itself.  The `alp-sdk` recipe has no option for CMSIS-DSP yet.

Output (under `build/tmp/deploy/images/e1m-v2n101-a55/`):
- `alp-image-edge-*.wic[.gz]` — full SD/eMMC image (bootloader excluded;
  it's already on xSPI).
- `alp-image-edge-*.wic.bmap` — block map of the wic (`wic.bmap` in
  `IMAGE_FSTYPES`); ship it as the bundle's `system_image_bmap` so the
  provisioning tool writes only the used blocks
  (see [provisioning-v2n.md](provisioning-v2n.md)).
- `Image` + `renesas/e1m-v2n101-x-evk.dtb` — kernel + the **carrier
  dtb** (composed from the SoC + SoM + E1M-X-EVK carrier dtsi and selected
  via the machine's `KERNEL_DEVICETREE`, so this is the e1m-x carrier dtb
  the shipped bootloader loads — the stock `r9a09g056n48-rzv2n-evk.dtb` is
  not built).

### Edge vs production image

Two images share one runtime (`alp-image-common.inc`: SDK, ROS 2 +
perception, GStreamer/libcamera, Mender, Weston, watchdog, networkd) and
differ only in posture:

| | `alp-image-edge` | `alp-image-prod` |
|---|---|---|
| Root login | passwordless (`debug-tweaks`) | locked; **SSH key-only** (key provisioned per unit) |
| Dev tooling | `libdrm-tests`/modetest, profilers | stripped |
| Discovery daemons | default | avahi/connman/ofono/rpcbind/tcf-agent trimmed |
| Branding | (set by `DISTRO`) | (set by `DISTRO`) |

Build the production image against the **`alp` distro** so the rootfs
carries an Alp identity (`/etc/os-release`, `/etc/issue`, the login
banner say `Alp SDK <version>`, read from `include/alp/version.h`) instead of the upstream
`Poky (Yocto Project Reference Distro)` reference-distro banner:

```bash
DISTRO=alp MACHINE=e1m-v2m101-a55 bitbake alp-image-prod
```

`DISTRO=alp` (`meta-alp-sdk/conf/distro/alp.conf`) is an identity-only
override of Renesas's `rz-vlp` — it inherits the entire BSP/graphics/Mender
feature set and changes no `DISTRO_FEATURES`, so it is equally usable for
`alp-image-edge`. The production hardening (no passwordless root, key-only
SSH via `alp-ssh-hardening`, trimmed services) lives in the image recipe,
not the distro.

> **Scope of the hardening:** it removes the remote *dev/debug daemons*
> (tcf-agent, zero-conf/RPC/telephony) and locks login. It does **not**
> constrain the ROS 2 payload: `alp-perception` + the ROS 2 stack ship in
> both images, and ROS 2's default DDS transport (FastDDS) opens
> unauthenticated discovery on **all interfaces**. On a deployed unit you
> must constrain it per deployment — `ROS_LOCALHOST_ONLY=1` for a single-host
> graph, a bound-interface FastDDS profile, or DDS-Security/SROS2 + a host
> firewall when the graph must be reachable across hosts. It is left to the
> integrator because the perception example documents a multi-host robot
> graph, so a forced loopback default would silently break it.

> **Kernel version pin:** the VLP-v5 `local.conf` template defaults to
> `PREFERRED_VERSION_linux-renesas = "6.12%"` — you **must** override this
> to `"6.1%"` (linux-renesas 6.1.141-cip43) for BSP v6.30 and AI SDK v8.00.  Leaving it at
> the template default causes a recipe mismatch and build failure.

> **Core ownership (kernel `do_configure`):** the linux-renesas bbappend needs
> to know which cores own the assignable peripherals. For a project build it
> renders the Linux fragment from the system-manifest
> (`ALP_SYSTEM_MANIFEST_PATH`, default `../alp-sdk/build/system-manifest.yaml`,
> written by `tan build`). With no manifest (a generic SoM image) the build
> warns and keeps the committed SoM-default fragment, which still carries the
> `renesas,cm33-owned-clocks` hold for the CM33's RSCI7 clocks.

> **Machine fragments:** `alp-image-edge` picks up per-machine `.cfg`
> fragments from `meta-alp-sdk/recipes-kernel/linux/`.  Merged
> unconditionally: `uio.cfg`, `rv3028-rtc.cfg`, `wifi-bt.cfg`,
> `trim-unused-storage-net-fs.cfg`, `no-kernel-audit.cfg`, and the generated `camera-sensors.cfg`. Per carrier:
> `display.cfg` and `tas2563-audio.cfg` (with kernel patches `0009` and
> `0014`). Opt-in camera DT: `ALP_CAMERA_CAM0` (see `v2n-camera-csi.md`); a
> Vision Components module also adds `camera-vc_mipi.cfg` and kernel patch `0038`
> (untested: compiled only, never run with a module).
> To build a minimal image without
> Weston/display, remove the `alp-lvgl-dashboard`, `weston`, and
> `weston-init` packages from `IMAGE_INSTALL` in your `local.conf` and
> drop the `display.cfg` fragment from the `SRC_URI` override.

## 4. Deploy the rootfs

The bootloader's `bootcmd` (rzv2n-dev config + the Alp 0002 patch)
loads `Image` from the ext4 rootfs `/boot` and then **reloads the
per-MACHINE board dtb** — `boot/e1m-v2n101-x-evk.dtb` on V2N101/V2N102/
V2N103, `boot/e1m-v2m101-x-evk.dtb` on V2M101/V2M102/V2M103 (each x103
MACHINE's `KERNEL_DEVICETREE` reuses its x101 sibling's dtb by design --
see the memory-tier rationale in `e1m-v2n103-a55.conf` /
`e1m-v2m103-a55.conf`) (issue #1175, closed as
#1252). The vendor env's hardcoded `boot/r9a09g056n44-dev.dtb` is a
filename **no Alp machine builds as a dtb**, on the eMMC branch as well as the
SD one, which is why the reload exists (the image links that name to the board
dtb so the vendor load succeeds harmlessly, #2637). If the dtb is missing from
`/boot`, the bootloader prints an error and **stops** — it does not
fall through and boot whatever devicetree is left in RAM.

The boot medium is auto-detected **per boot**: if an SD card is
present and holds `boot/Image` on partition 2, root = `/dev/mmcblk1p2` (the carrier microSD, `&sdhi1` — see
`e1m-x-evk.dtsi`), otherwise eMMC `/dev/mmcblk0p2`
(`ALP_BOOT_DEVICE ?= "emmc"` names the provisioning default, not a
build split). **Bench-confirmed 2026-09-29 on E1M-V2M103
2026W38-0001:** U-Boot takes the SD branch only when `mmc dev 1`
succeeds AND `boot/Image` exists on partition 2, otherwise it boots the
eMMC (a data card in the slot boots the eMMC); this selection is
independent of the DSW1 boot-mode switch. DSW1
(BOOT 2 = xSPI) only selects where **BL2/FIP** load from at boot ROM
time; it does not choose the Linux root device. Removing the microSD
falls through to eMMC (`root=/dev/mmcblk0p2`, HS200) with no DSW1
change required. The kernel cmdline is rebuilt by the Alp override
with `console=ttySC0,115200` pinned; dev builds keep `earlycon`.

**Production boot variant:** set `ALP_PROD_BOOT = "1"` for
release-bundle builds only — quiet cmdline (`quiet loglevel=4`, no
earlycon), `BOOTDELAY=0`, and keyed autoboot whose stop string is
injected by the internal release pipeline (an un-overridden prod build
has no stop sequence at all). Dev/bench builds keep the open 2 s
prompt. See `meta-alp-sdk/recipes-bsp/u-boot/u-boot/prod-boot.cfg`.

- **Full image:** write the `.wic` to the target device (eMMC via
  USB-gadget/`dd`, or SD via your host).
- **Fast dev iteration** (kernel/dtb only): copy `Image` +
  `e1m-v2n101-x-evk.dtb` into the running rootfs `/boot` over the
  network (`ssh root@<board> "cat > /boot/<f>" < <f>`) and reboot.
  (Plain `scp` *upload* to the board's dropbear can silently no-op; the
  `ssh cat >` redirect is reliable.)

## 5. Boot + verify

Console on E1M `UART0` @ 115200. After login (`root`), the carrier
smoke checks:

```bash
cat /proc/device-tree/model            # ALP e1m-x carrier + v2n-m1 SoM …
dmesg | grep -i over-current || echo none   # expect: none (suppressed via spurious-oc, errata E3)
grep timing /sys/kernel/debug/mmc0/ios      # expect: 9 (mmc HS200) -- HS-52 fallback means the eMMC rail fix regressed
i2cdetect -l                            # expect i2c-0/1/2/8 only
ethtool end0 | grep "Link detected"     # PHY attaches stmmac-N:02
cat /proc/version                       # expect "alp@alp-sdk", no "-dirty"/no personal host
```

The boot banners are pinned for traceability: BL2/BL31 read
`v2.10.5(release):alp`, U-Boot `2024.07-alp+`, kernel `alp@alp-sdk` —
all without a `-dirty` flag, upstream SHA, or builder `user@host`. A
drift back to `-dirty` means `BUILD_STRING` / `CONFIG_LOCALVERSION_AUTO`
regressed.

(End-to-end link needs the MDI-reversal layout fix — see
[`errata-e1m-x-v2n.md`](errata-e1m-x-v2n.md) E1 — until the respin, a
pair-mirror cable links at 100M.)

### CAN-FD

> **Do not connect a CAN bus, a CAN adapter or a cable between the two CAN ports to
> an E1M-X V2N/V2M module yet.** We have not confirmed how the CAN signals are routed
> on the module and the carrier. Until then, treat the CAN pads as direct SoC signals:
> bus voltages could damage the module. See
> [#2332](https://github.com/alplabai/alp-sdk/issues/2332).

Measured on 2027-01-02 on one E1M-V2M103 on the E1M-X EVK, with the CAN controller off
and nothing knowingly connected to the ports:

- A 99 ms low pulse on the CAN transmit pin appeared on the receive pin of the same
  channel for its full length. This was so on both channels, 5 of 5 times each, with the
  standby line low and again with it high.
- With none of the four pins driven, all four read low. The SoC's own pull-up on either
  pin of a channel then raised both pins of that channel, and the other channel did not
  react.

**A working CAN transceiver does not behave like this.** Other modules have not been
tested this way.

**Both CAN-FD channels are off by default on Linux.** With the channels enabled,
the four CAN pins are assigned to the CAN controller from boot, before any user starts
CAN. With a channel off, there is no network interface for it, `alp_can_open()` returns
`NULL` and `alp_last_error()` is `ALP_ERR_NOT_READY`.

#### Enable the channels on your carrier

Do this only on purpose, and connect nothing to the ports: the note above still
applies. Add this to your board `.dts`, **after** `#include "e1m-v2n-ownership.dtsi"`:

<!-- can-fd-enable: checked against the generator by tests/scripts/test_gen_linux_ownership_dt.py -->
```dts
&pinctrl {
	e1m_can0_pins: e1m-can0 {
		pinmux = <RZV2N_PORT_PINMUX(8, 7, 5)>, /* P87 = CANFD3_CRX3 */
			 <RZV2N_PORT_PINMUX(8, 6, 5)>; /* P86 = CANFD3_CTX3 */
	};

	e1m_can1_pins: e1m-can1 {
		pinmux = <RZV2N_PORT_PINMUX(8, 5, 5)>, /* P85 = CANFD2_CRX2 */
			 <RZV2N_PORT_PINMUX(8, 4, 5)>; /* P84 = CANFD2_CTX2 */
	};
};

&canfd {
	pinctrl-0 = <&e1m_can0_pins>, <&e1m_can1_pins>;
	pinctrl-names = "default";
	status = "okay";

	channel3 {
		status = "okay";
	};

	channel2 {
		status = "okay";
	};
};

/* Drives the CAN standby line low from boot on. */
&reg_can_stby {
	status = "okay";
};

/* Interface name of E1M_X_CAN0 and E1M_X_CAN1. */
/ {
	alp,e1m-can-netdev = "can1", "can0";
};
```

To enable one channel only, leave out the pins and the channel node of the other one and
set the map to `"can0", ""` (only `E1M_X_CAN0`) or `"", "can0"` (only `E1M_X_CAN1`).

The two channels are then network interfaces:

| E1M bus | Linux interface | SoC channel |
|---|---|---|
| `E1M_X_CAN0` | `can1` | CANFD3 (P86/P87) |
| `E1M_X_CAN1` | `can0` | CANFD2 (P84/P85) |

**The Linux numbers are swapped**, because `rcar_canfd` counts the channels
upwards. `/proc/device-tree/alp,e1m-can-netdev` holds the interface name of each
E1M bus (index = bus number), and `alp_can_open()` uses it.

The interfaces stay down until you set a bitrate. The devicetree has none, and
`<alp/can.h>` does not set one either. With nothing connected to the ports:

```bash
tr '\0' '\n' < /proc/device-tree/alp,e1m-can-netdev    # can1, can0
ip link set can1 type can bitrate 500000 dbitrate 2000000 fd on    # E1M_X_CAN0
ip link set can1 up
ip -d link show can1                                   # clock, timing, state
```

**Set both bitrates with `fd on`, also if you send only classic frames.** The driver
refuses `fd off` (`RTNETLINK answers: Operation not supported`), and the port then
does not come up because its data bitrate is missing.

#### Standby line and the GD32 firmware

The CAN standby line is GD32 `PB13` (bridge line 20, `can-stby`). Linux does not drive
it by default. With `&reg_can_stby { status = "okay"; };` Linux drives it low on every
boot.

```bash
dmesg | grep -i -e 'GD32 bridge protocol' -e can-stby -e rcar_canfd
grep can-stby /sys/kernel/debug/gpio                   # "out lo" = the line is low
```

**`out lo` means only that the line is low.** It does not show that a transceiver is
active.

The CAN interfaces exist before the GD32 bridge answers: after about 1.7 s and 5 s in
one cold boot of an E1M-V2M103 with an earlier devicetree. The line goes low only after
the bridge answers.

The line needs GD32 bridge protocol 0.13 or newer. On an older bridge the driver
refuses it: the `reg_can_stby` regulator does not probe, and the rest of the
bridge (Wi-Fi and Bluetooth enable, panel reset, I2C3) is not affected. The CAN
interfaces still appear. This follows from the driver source; it has not been run on a
module with such a bridge.

#### What has been tested

On an E1M-V2M103, with the kernel 6.1.141-cip43 and a devicetree that enables both
channels and the standby line (the same nodes and values as in the snippet above):

- After a cold start on 2027-01-02, both interfaces registered (3 of 3).
- After a warm reboot on 2026-12-29, both channels registered after 2.0 s, with a CAN
  clock of 80 MHz. `E1M_X_CAN0` was `can1` and `E1M_X_CAN1` was `can0`.
- P84 to P87 were at function 5, and `can-stby` was `out lo`.
- A classic frame on a lone node, measured on both ports on 2027-01-02:
  - At 250 kbit/s and at 500 kbit/s, with the driver's default sample point (0.875), it
    ended in ERROR-PASSIVE with ACK errors only. **This is no proof of a working
    transceiver:** on the measured module the receive pin simply follows the transmit pin.
  - At 1 Mbit/s (sample points 0.750 and 0.875), and at 500 kbit/s with sample point
    0.750 or 0.800, it went BUS-OFF.
- **An FD frame with bit-rate switching (BRS) on a lone node goes BUS-OFF.** Measured on
  2027-01-02 at 500 kbit/s + 2 Mbit/s and at 500 kbit/s + 1 Mbit/s. An earlier devicetree
  with the same pins did the same on 2026-09-30. The cause is open.
- `restart-ms 100` and `tdc-mode manual` were accepted with the interface down. No
  frame has been sent with `tdc-mode manual`.
- Wi-Fi, Bluetooth, Ethernet and the DX-M1 were detected in the same state as with
  the old devicetree, and an application drew on the display. Wi-Fi and Bluetooth
  traffic was not tested.

**Not proven yet:**

- How the CAN signals are routed on the module and the carrier.
- **No frame has been exchanged with another node.**
- The devicetree of the V2N modules has not been booted.
- The default devicetree, with both channels off, and the snippet itself have not been
  built into a kernel image or booted.

#### Two-node test: on hold

`tests/hil/v2m103-x-evk/v2m103-can-two-node.yaml` is on hold. It always reports `SKIP`
and does not touch the CAN ports. Do not wire the two ports together for it. It can come
back when the routing of the CAN signals is confirmed.

### Hand-building the kernel (outside bitbake)

The bitbake kernel banner is branded automatically. A **manual** kernel
build does **not** source the recipe, so export the same identity to
avoid leaking your own `user@host` into the banner:

<!-- cross-platform-lint:ignore -->
The Linux kernel's own build system is GNU `make` (there is no
`west`/`cmake` substitute for it) and this whole page's Prerequisites
(§1) already scope the entire Yocto/kernel-build flow to a Linux host
or WSL2 Ubuntu -- this is not a Windows-native tutorial to begin with.
```bash
export KBUILD_BUILD_USER=alp KBUILD_BUILD_HOST=alp-sdk
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= -j"$(nproc)" Image
```
<!-- cross-platform-lint:resume -->

## CA55 CPU frequency cap (1.7 GHz default, 1.8 GHz opt-in)

The image ships the conservative Renesas default: the CA55 cluster tops out
at **1.7 GHz @ 0.9 V**. The RZ/V2N silicon is datasheet-rated to **1.8 GHz @
0.9 V** (same rail — the only difference is a ~6 % clock bump, not a higher
voltage), validated on E1M-V2M101 silicon (5 min 4-core soak: no miscompute,
no throttle, 56 °C peak). It is left opt-in because 1.8 GHz is the datasheet
ceiling, so per-unit timing (Fmax) margin is thinner there.

To raise the cap to 1.8 GHz, flip one line in the SoM dtsi
(`meta-alp-sdk/recipes-kernel/linux/linux-renesas/e1m-v2n-som.dtsi`):

```c
#define ALP_CA55_1P8GHZ 1   /* 0 = 1.7 GHz (default), 1 = 1.8 GHz */
```

…or pass it to the kernel dtb build without editing the file
(`-DALP_CA55_1P8GHZ=1`). The change is SoM-level, so it applies to all six
V2N-family SKUs. Validate your own silicon + thermals before enabling it
fleet-wide.

## Verified kernel boot: signed FIT (opt-in)

> **BENCH-UNVERIFIED.** The U-Boot and the signed kernel FIT build, and the
> FIT, `bootcmd` and control-dtb key were inspected, but a unit has never
> booted this way. The failure mode is a **reset loop** (no U-Boot shell, a
> failed boot resets) that only an external eMMC / FIP reflash recovers: try
> it on a unit you can reflash from outside.

By default U-Boot loads a **raw** `Image` + dtb from `/boot` and boots them
with no integrity check. The opt-in builds the kernel as a **signed
`fitImage`** (kernel + dtb in one FIT, **RSA-2048 / SHA-256** over the
configuration so the two are bound together) and builds U-Boot to boot and
verify it. Enable it in `conf/local.conf`:

```bash
ALP_FIT_SIGNED = "1"
require conf/include/alp-fit-signing.inc
```

When off (the default) the build is unchanged. When on:

- the kernel deploys `/boot/fitImage` signed with a **generated dev key**
  under `build/alp-fit-keys/` (gitignored build dir; never ship it);
- U-Boot (patch `0018`, `fit-signed.cfg`) loads `/boot/fitImage` from the
  eMMC and runs `bootm` on the configuration node of the board dtb. The
  public key is embedded in the control dtb of the U-Boot in the FIP as a
  `required = "conf"` key, so a FIT that is unsigned or fails verification
  is not booted, and U-Boot halts at start-up if that key is missing;
- there is no fallback: no `/boot/Image`, no microSD, no
  `booti`/`bootz`/`go`/`bootelf`/EFI/network/serial-download/`source`
  commands, no legacy image format, and no way to interrupt autoboot
  (`CONFIG_BOOTDELAY=-2`). A boot that fails ends in `reset`;
- the OpenCV accelerator and codec firmware blobs (`OpenCV_Bin.bin`,
  `Codec_Bin.bin`) are **not** preloaded, because they would be loaded
  without a signature check.

The **bootloader (FIP) must be rebuilt and reflashed together with the
image**: a FIP from a default build still `booti`s `/boot/Image` and finds
none. With no U-Boot shell, an image that does not verify boot-loops; reflash
the eMMC from outside the unit.

> **Not a complete secure-boot chain.** The key is a dev key (anyone who can
> build can sign), TF-A does not verify the FIP, and there is no
> anti-rollback: an older, validly signed FIT still boots. TF-A trusted boot,
> the production key custody and anti-rollback are separate, owner-decided
> steps tracked in `alp-sdk-internal`. The §4 "Fast dev iteration" copy-`Image`
> recipe does not apply while the flag is on.

## Dev-kit package feed (opkg)

Dev boards can take `alp-sdk` and `alp-sdk-dev` without a
reflash, from a **signed opkg feed** published per image release line and per
machine. **Dev kits only: this is not a field-update channel.** Field devices
stay on image-based A/B OTA (Mender).

**Adding the feed.** An `alp-image-edge` image built with
`require conf/distro/include/alp-devkit-feed.inc` (in `local.conf`) already has
it (`alp-image-prod` never does: it fails the build if the fragment is set): opkg with GPG and HTTPS support, `/etc/opkg/alp-devkit-feed.conf`
(`option check_signature 1`) and the Alp feed public key
(`keys/alp_devkit_feed_signing.pub.asc`, fingerprint
`2B7807E20B75B471BF88FD7AC9AB032782D3143B`) in the opkg keyring. The fragment also switches the build to the ipk
packager (`PACKAGE_CLASSES = "package_ipk"`; the poky default is rpm), so a
dev-kit image is a different build from a stock one. Then, on the board:

```sh
opkg update && opkg upgrade alp-sdk
```

`opkg update` fails if the index signature does not verify; there is no
unsigned fallback.

**Where it lives.** One feed is built per MACHINE of the image:
`e1m-v2n101-a55` .. `e1m-v2n103-a55` and `e1m-v2m101-a55` .. `e1m-v2m103-a55`
(feeds for the N48 machines `e1m-v2n104..106-a55` / `e1m-v2m104..106-a55` are pending). The feed of release line `0.17` for machine
`e1m-v2n101-a55` is the GitHub Release tagged `feed-v0.17-e1m-v2n101-a55`
(`feed-v<major.minor>-<MACHINE>`). opkg needs `<base>/Packages.gz` and every
`<base>/<ipk>` by name under one base URL, and a release's assets are a flat
namespace, so the feed is **one release per line and machine** whose assets are
a single merged `Packages`, `Packages.gz`, `Packages.sig` and the ipks
(the allowlisted packages of `all` + the machine arch); the base URL is
`https://github.com/alplabai/alp-sdk/releases/download/<tag>`. The release is
refreshed in place, so the URL stays stable. Each release also carries
`<tag>.tar.gz`, the same files for hosts that cannot use the URL
as a base: unpack it and use `src/gz alp-devkit file:///path/to/feed` in a
`/etc/opkg/*.conf`.

**ABI.** Keep the image and the feed on the same line. While the SDK is 0.x the
minor is part of the soname (`libalp_sdk.so.0.17`), so an upgrade cannot load an
incompatible library into an app linked against the old one: moving to the next
line means a new image, not `opkg upgrade`. The feed publishes only an
allowlist of our packages (`alp-sdk`, `alp-sdk-dev`,
`alp-devkit-feed-config`) from the `all` and machine-arch dirs; it carries no
tune-arch (`cortexa55-nocrypto` on N44 machines, `cortexa55` on N48, `aarch64`) packages and no poky/BSP packages. It can
therefore only **upgrade packages already in the image** whose dependencies are
already installed: a package that adds a new dependency, or `alp-sdk-dev` when the
image lacks its tune-arch RDEPENDS, cannot be resolved from it. The example
packages are not published: they are tune-arch until their recipes become
MACHINE_ARCH (#2850 item 2). The packager fails when an allowlisted package is
missing from the index, a stanza has no `SHA256sum:`, an ipk name falls outside
`[A-Za-z0-9._-]`, or there are more assets than a GitHub release allows (1000).

**Building and signing (release builder only).** The published signature is
made by `scripts/package_devkit_feed.sh` (below), with its own `--gnupghome` and
`--key`. `conf/distro/include/alp-devkit-feed-sign.inc` plus
`GPG_PATH = "<gnupg home holding the key>"` is optional: it turns on Yocto's
`sign_package_feed` for the per-arch `Packages` indexes, and those per-arch
signatures are not published or read by anything. A customer build needs
neither. The private key lives only in `alp-sdk-internal/signing/`
and in the internal runner's secret store; signing never runs in public
Actions. After `bitbake alp-image-edge package-index`,
`scripts/package_devkit_feed.sh --ipk-dir tmp/deploy/ipk --machine <MACHINE> --tag <tag> --out <dir>`
merges the arches into the flat feed, signs it, verifies the signature against the
committed public key and writes the tarball (`--out` must be empty or new); the
internal `devkit-feed` workflow uploads the result to the release.

## Notes

- **Multimedia (opt-in).** `IMAGE_FEATURES += "alp-multimedia"` adds GStreamer
  good/bad/libav/rtsp-server, LGPL-only ffmpeg and the Renesas OMX codec stack; it
  needs `LICENSE_FLAGS_ACCEPTED` lines. See [v2n-multimedia.md](v2n-multimedia.md).

- **Multi-source xSPI NOR.** The flash in the "NOR flash (variant per
  SKU)" slot can come from more than one vendor — see
  [`soms/v2n.md`](soms/v2n.md). The bootloader build enables the
  GigaDevice, Macronix, Winbond, ISSI and STMicro/Micron parts via
  `meta-alp-sdk/recipes-bsp/u-boot/u-boot/xspi-multisource.cfg`, and
  U-Boot's `sf probe` finds the fitted part by its JEDEC id. This is
  bench-proven for a GigaDevice LX-family part only; the other vendors
  are not tested on a module. Generic SFDP probing stays off, because it
  needs `CONFIG_SPI_FLASH_BAR` off and this U-Boot's Renesas xSPI driver
  sends only 3 address bytes. So a part whose JEDEC id is not in U-Boot's
  table is not found. **Known limit:** this U-Boot's Renesas xSPI driver fails reads that cross the
  16 MiB boundary (bench-observed `Read: ERROR 1` at `0xFFFF00+0x200`)
  — boot content must stay below 16 MiB. Writes above 16 MiB are
  untested.
- Audio is currently **disabled** in the DT (no DA7212 on the carrier);
  it returns once the TAS2563 routing lands (see the integration doc,
  gap 3).
- **Validation (AI SDK v6.30 bake below; v8.00 `alp-image-edge` since baked from this tree and bench-run piecewise on E1M-V2M103 on 2026-12-18, rootfs not reflashed, clean-flash boot unverified, see [`bring-up-drpai-v2n.md`](bring-up-drpai-v2n.md)):** `core-image-minimal` baked clean on WSL (BSP v6.30,
  bitbake-layers) 2026-05-26 — DT patches apply, carrier dtb + `.wic.gz`
  produced.  A `drpai`-OFF `alp-image-edge` bake has since completed too
  — see [`docs/bring-up-drpai-v2n.md`](bring-up-drpai-v2n.md)'s status
  banner for the task count and artefact.  On-bench boot and a
  `drpai`-enabled bake are the remaining gates.

For a product's own carrier and downstream layer see
[`v2n-custom-carrier.md`](v2n-custom-carrier.md).
