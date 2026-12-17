# AEN A32 Linux boot chain (E1M-AEN803)

Linux 6.12.6 on the Cortex-A32 of the Alif Ensemble E8, booted from MRAM by
TF-A BL32 with the OSPI0 HyperRAM as System RAM. No U-Boot, no BL31, no
Yocto: the chain is a pinned TF-A, a pinned kernel and a busybox cramfs, all
built by one script. Closes the build side of #1972 and the TF-A HyperRAM
side of #1970.

Maintained by **Alp Lab AB**.

## Hardware requirement (read first)

> **Needs an E1M-AEN803 with the OSPI0 clock-pair correction.** The module
> HyperRAM (Infineon `S80KS5122GABHM02`, 64 MiB, OSPI0 CS0) is wired with
> `CK`/`CK#` swapped on 2626-R2. The chain runs the kernel's RAM from that
> part, so it only boots on:
>
> - a **2626-R2 module with R17/R18 crossed and R12 removed** (hand rework,
>   bench-proven), or
> - the **R3 PCB** (fixes it at U9).
>
> On any other module (unreworked R2, any other SKU) the kernel hangs or
> panics when it first touches the HyperRAM. The build refuses to run unless
> you state the board:
>
> ```sh
> export ALP_AEN_A32_HW=aen803-r17r18    # or aen803-r3
> ```
>
> `scripts/aen_a32/gen_atoc.py` enforces the same gate (`--hw`).

Bench evidence (2026-12-15): E1M-AEN803 `2026W36-0003` and `2026W36-0009`
(2626-R2, R17/R18 crossed, R12 removed): `MemTotal: 55784 kB`, full 64 MiB
XIP read/write test 0 errors, 16 MiB random-file hash stable, gzip round
trip, survives a cold power cycle.

## What it is

| MRAM address | Image | In the ATOC | Notes |
|---|---|---|---|
| `0x80002000` | `bl32-hr.bin` | `BOOTLOAD` (`boot`) | TF-A SP_MIN, XIP |
| `0x80010000` | `aen-evk-hr-dtb.bin` | `A32_DTB` | passed to Linux in r2 |
| `0x80020000` | `xipImage.bin` (~2.29 MB) | `A32_APP` | XIP kernel, must stay below `0x80380000` |
| `0x80380000` | `aen-rootfs.bin` (1 MiB) | `A32_ROOT` | static busybox cramfs, read in place |
| (ATOC) | `HP_APP` / `HE_APP` | M55 stubs | Alif's, from the SETOOLS tree |

Console: UART5 (`P3_4`/`P3_5`, alternate function 2), 115200 8N1, `ttyS0`
(UART2 is disabled in the DT so it cannot steal `ttyS0`).
`init=/init`; the rootfs `/init` mounts proc/sysfs/devtmpfs and execs `sh`.

`CONFIG_MTD_PHYSMAP_LEN` is `0x1FA000`, not the defconfig's `0x200000`, so
the cramfs window ends before the boot table the SE places at the top of MRAM.

## Where each part comes from

| Part | Source | What the SDK carries |
|---|---|---|
| TF-A | `alifsemi/trusted-firmware-a_alif` branch `alif_lts-v2.10.8` @ `59a39e0` | `firmware/aen-a32-linux/tfa/0001-alif-alp-e1m-aen-a32-bsp.patch` |
| Kernel | `alifsemi/linux_alif` branch `v6.12-dev` @ `8441e327d`, `devkit_e8_unicore_defconfig` | `firmware/aen-a32-linux/linux/0001-arm-dts-alif-add-alp-e1m-aen-evk.patch` (carrier DTS) and `alp-aen-a32.cfg` |
| Rootfs | busybox 1.36.1 (sha256 pinned in `pins.env`) | `firmware/aen-a32-linux/rootfs/` (config, `/init`, `inittab`, `rcS`) |
| ATOC config | generated | `scripts/aen_a32/gen_atoc.py` |

### TF-A HyperRAM init (#1970)

The TF-A patch adds `plat/alif/common/drivers/ospi/alp_hyperram.c`, a
HyperBus driver for the `S80KS5122` on OSPI0 SS0 (the part TF-A had no driver
for), plus the UART5 console knobs and the OSPI0 NOR (ISSI `IS25WX256`)
bring-up. The settings that matter, all bench-proven on the reworked units:

- XIP window armed per Alif's `ospi_hyperbus_xip_init` (`HB_AES_RXDS_DELAY`
  = `0x0B0B`).
- **XIP `CTRLR0.DFS = 16`, not Alif's 32.** With DFS=32 plus
  `XIP_WRITE_CTRL.DFS_HC`, every byte or halfword write whose address has
  bit 1 set lands 2 bytes low (word writes and all reads are fine, so word
  tests pass). Linux then fails its first zlib inflate
  (`cramfs: Error -3 while decompressing!`). The mode is fixed at boot: data
  written under one DFS reads halfword-swapped under the other. A sub-word
  write check in the boot probe catches a regression.
- `CR0` is never written (power-on default `0x8F2F`; `0x8F2D` after boot).
- The OSPI0 NOR (`ALP_NOR_ON_OSPI0`) is not used by this chain; on the
  corrected clock pair it needs `SCPH=1` (and `rx_sample_dly` 3 at 100 MHz).
- `ALP_HYPERRAM_DIAG_ONLY=0` arms XIP; `ALP_HYPERRAM_QUICK=1` skips the
  clock-pair diagnostics. Both are valid only on a corrected module, which is
  why `build.sh` is gated.
- BL32 maps `0xA1000000..0xA1FFFFFF` cacheable (A32 cached-access test).

The M55-HE cannot drive OSPI0 (imprecise BusFault on any write to
`0x83000000`); only the A32, BL32 and the debug AXI-AP can.

## Build

Host: Linux, git, make, `mkfs.cramfs` (util-linux), `curl`, Python 3.

- TF-A: `arm-zephyr-eabi-` (Zephyr SDK 1.x, override `TFA_CROSS`).
- Kernel and busybox: `arm-none-linux-gnueabihf-` (Arm GNU Toolchain
  13.3.rel1, override `LINUX_CROSS`); the kernel build also needs
  `flex bison libelf-dev libssl-dev`.

```sh
export ALP_AEN_A32_HW=aen803-r17r18          # or aen803-r3
scripts/aen_a32/build.sh all                 # or: tfa | kernel | rootfs | atoc
```

Output (default `build/aen-a32-linux/`): `images/{bl32-hr.bin,
aen-evk-hr-dtb.bin,xipImage.bin,aen-rootfs.bin}`, `e1m-aen-evk-linux-hr.json`,
`SHA256SUMS`. `TFA_SRC` / `LINUX_SRC` point at existing clones (copied, never
modified) instead of fetching.

Reproducibility against the bench-proven images (2026-12-15), built with
`KBUILD_BUILD_USER=caner KBUILD_BUILD_HOST=alplab-gw` (the proven banner; the
default identity is `alp@alp`, which only changes the banner text):

- `aen-rootfs.bin` (sha256 `b346190a...`), `aen-evk-hr-dtb.bin` (to its last
  byte; SETOOLS pads it to 36464) and the ATOC JSON are byte-identical.
  cramfs ownership is fixed to 1000:1000 with `fakeroot`, so it does not
  depend on the builder.
- `xipImage.bin` is byte-identical (the proven file is it plus 3 zero bytes of
  SETOOLS padding). The kernel banner is compiled with an empty build number
  and date, so `KBUILD_BUILD_VERSION`/`_TIMESTAMP` must stay unset; `build.sh`
  pins the final `#3 ... Sat Sep  5 14:50:58 UTC 2026` through `.version` and
  a `date` shim instead.
- `bl32-hr.bin` matches except the `Built: <time>, <date>` banner (and
  `BUILD_STRING`).

## Flash

SETOOLS (`app-gen-toc`, `app-write-mram`) is license-gated and not
redistributed; get it from Alif (`SETOOLS_DIR`, see
[scripts/bench/aen/README.md](../scripts/bench/aen/README.md)). **Use Flow A
over the SE-UART** ([aen-bench-bringup.md](aen-bench-bringup.md)); it goes
through the Secure Enclave, so no core has to be halted.

```sh
cd "$SETOOLS_DIR"
cp <out>/images/*.bin build/images/
cp <out>/e1m-aen-evk-linux-hr.json build/config/
./app-gen-toc -f build/config/e1m-aen-evk-linux-hr.json
./app-write-mram -c "$SE_UART" -p     # y at the revision prompt; ~4 min
```

Traps, all measured:

- `app-write-mram -p` writes the whole package; `-i` rejects every path form.
  A `Malformed packet received from target` failure is cured by a retry.
- SETOOLS pads staged images in place (`bl32` 20621 to 20624 bytes and so
  on); that is padding, not corruption.
- **Never write MRAM while the A32 is XIP-executing from it** (Flow D, J-Link
  `loadbin`): the halt gate halts an M55, not the A32, and the write tears
  the running kernel. Flow D is only safe for ranges the resident chain does
  not execute, or with the A32 stopped.
- Prefer a slot with an SE-UART for any A32 MRAM work: a torn ATOC leaves
  nothing to halt and SETOOLS is the only way back.

Expected boot (UART5): `Linux version 6.12.6+`, `psci: PSCIv1.1 detected in
firmware`, `Memory: ...` with a HighMem zone to `0xa3ffffff`, a shell, and
`MemTotal: 55784 kB` in `/proc/meminfo`. The SE boot table
(`gettoc`) lists `BOOTLOAD` as `u VB` and `A32_APP` as `u V`.

## Not covered

No Yocto `MACHINE` yet (`e1m-aen*-a32` stay placeholders; see
`meta-alp-sdk/README.md`). Unreworked 2626-R2 modules are unsupported: a
variant without the HyperRAM would need a separate DTB and
`ALP_HYPERRAM_EN=0`, and is not built here. Signal integrity of the hand
rework is not characterised beyond a 100 MHz baud. The TF-A patch still
carries the unused Winbond W958 driver and the bring-up diagnostics from the
bench branch.
