# AEN A32 Linux boot chain (E1M-AEN803)

Linux 6.12.6 on the Cortex-A32 of the Alif Ensemble E8, booted from MRAM by
TF-A BL32 with the OSPI0 HyperRAM as System RAM. No U-Boot, no BL31, no
Yocto: the chain is a pinned TF-A, a pinned kernel and a busybox cramfs, all
built by one script. Closes the build side of #1972 and the TF-A HyperRAM
side of #1970.

Maintained by **Alp Lab AB**.

## Hardware requirement (read first)

> **Needs an E1M-AEN803 with the OSPI0 HyperRAM clock-pair correction.** The
> chain runs the kernel's RAM from the module's 64 MiB HyperRAM (OSPI0, CS0),
> and on a R2 module as built that part does not answer. It boots only on:
>
> - a **reworked R2 module** (bench-proven), or
> - the **R3 PCB** (expected to work; not built or verified yet).
>
> On any other module BL32 panics at boot with `HyperRAM not answering`; an
> image built without that check would hang or panic in the kernel. The
> build refuses to run unless you state the board:
>
> ```sh
> export ALP_AEN_A32_HW=aen803-r2-ckfix    # corrected R2 module
> # export ALP_AEN_A32_HW=aen803-r3        # R3: unverified
> ```
>
> `scripts/aen_a32/gen_atoc.py` enforces the same gate (`--hw`). Rework
> details are in the internal repository.

Bench evidence (2026-12-15): two corrected E1M-AEN803 modules,
`MemTotal: 55784 kB`, full 64 MiB XIP read/write test 0 errors, 16 MiB
random-file hash stable, gzip round trip, survives a cold power cycle.

That evidence is for the image before #3275, which had a larger flash window.
The image with the window described below was tested on one E1M-AEN803
(2026-12-24): three warm restarts with the reset pin and three cold power
cycles gave one clean boot each, both M55 cores kept running, and more than ten
minutes brought no new kernel warning. Linux reports the smaller window, its
hash of the flash device equals the root file system image, and opening the
device for writing is refused. After shutdown the whole MRAM was as written,
the boot package included. A crash of this kernel was
tested once, for #3289: it restarted. Whether a crash changes the MRAM was not
checked.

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
`init=/init`; the rootfs `/init` starts BusyBox init as process 1.
`/etc/init.d/rcS` mounts proc/sysfs/devtmpfs and prints the banner, and then a
shell starts on `ttyS0`. After `exit`, a new shell starts.

### The flash window

Linux maps the root file system slot, `0x80380000` to `0x8047ffff`, as the
flash device `physmap-flash.0`. `scripts/aen_a32/mram_map.py` writes
`CONFIG_MTD_PHYSMAP_START` and `CONFIG_MTD_PHYSMAP_LEN` from `MRAM_ROOTFS` and
`ROOTFS_SIZE` in `pins.env`, so the window is always the slot. The size must be
a power of two, because the kernel rounds the flash size down to one.

- **Boot package.** It ends at `0x80580000` and its start depends on its size.
  The 32 KiB from `0x80578000` are reserved for it. The build stops when the
  window or an image reaches `0x80578000`. Images before #3275 used a window of
  `0x1FA000` bytes, which ended at `0x8057a000`, inside that area.
- **Read-only, with a limit.** The kernel opens the window with its ROM driver
  (`map_rom`), which refuses every write and erase. The build stops when a
  probe that writes flash commands is enabled. But the kernel's own mapping of
  the window is still writable, so a crashing kernel can damage the root file
  system. It can no longer reach the boot package through this window.

### M55 programs that store data in the MRAM

The board files of the M55-HE have a partition for application data,
`storage_partition`, at `0x80560000` to `0x80577fff`. Zephyr settings, and so
[persistent PSA keys](persistent-psa-keys.md), are stored there.

- **With the images in the table above there is no conflict.** They end at
  `0x8047ffff`.
- **With a larger root file system there can be one.** The flash window of images
  before #3275 went up to `0x80579fff`, and on one module the root file system
  filled this partition. On such a module an M55 program that
  stores data destroys the root file system, without a warning. Linux in turn
  has no protection against it.
- **The M55 program slots overlap this chain in any case:** the M55-HE slot is
  `0x80010000` to `0x802affff` and the M55-HP slot `0x802b0000` to `0x8054ffff`.
  An M55 program that you write to its slot replaces parts of Linux.

Check the partition before the first start of such a program; the guide for
persistent PSA keys says how.

### On-chip SRAM belongs to the M55 cores

> **Tested on one E1M-AEN803 on its EVK** (2026-12-28); the temperature was not measured.
> Other E1M-AEN modules were not measured. The results are at the end of this
> section. Test results in other sections are from the layout before it, in
> which Linux also uses the on-chip SRAM.

Linux uses only the 64 MiB HyperRAM, `0xa0000000` to `0xa3ffffff`. Its page
tables and data start at the bottom of that range.

| Address for the A32 | Address for the M55 cores | Who uses it |
|---|---|---|
| `0x02000000` to `0x023fffff` | the same | SRAM0: free for the M55 cores |
| `0x02400000` to `0x027dcfff` | `0x08000000` to `0x083dcfff` | SRAM1: not used by Linux. Stay out, see below |
| `0x027dd000` to `0x027ddfff` | `0x083dd000` to `0x083ddfff` | SRAM1: page for messages between the cores |
| `0x027de000` to `0x027fdfff` | `0x083de000` to `0x083fdfff` | SRAM1: BL32. Overwriting it breaks the A32 |
| `0x027fe000` to `0x027fefff` | `0x083fe000` to `0x083fefff` | SRAM1: page for messages to the Secure Enclave |

- **Check which Linux is on the module before you load an M55 program that
  uses SRAM0 or SRAM1.** An older image of this chain uses `0x02000000` to
  `0x027dcfff` as its RAM. Loading a program there overwrites that kernel.
  After such a crash on one board, saved kernel registers were found inside the
  boot package, and no M55 core started any more. In Linux, `/proc/iomem` shows
  the layout: the new one has no `System RAM` below `0xa0000000`.
- **`tan flash --ram` still refuses a program that has code or data in SRAM0**
  when the boot list of the module starts Linux
  (`flash.ram-memory-used-by-a32`). tan cannot tell the new layout from the old
  one. A program that you write to the flash is not checked for this.
- **Keep M55 programs out of all of SRAM1.** This is a precaution. Linux does not
  use the lower part any more, but nobody has measured on a board that an M55
  program there leaves BL32 alone.
- **`os: "off"` does not stop Linux.** `os: "off"` for `a32_cluster` in
  `board.yaml` only leaves the A32 out of your build. A Linux that is already
  in MRAM still starts at every reset, until a boot package that does not list
  it replaces the current one (see the section "Flash" below).
- **While Linux runs, no M55 program may enter STOP or STANDBY, or quiesce the
  power domains of the module.** The HyperRAM now holds the whole kernel. By
  default the SDK holds its reset pin P15_6 (`OSPI0_RESETn`) low in these two
  modes on the E1M-AEN803 (domain `ext_ram`), and Linux dies. This needs no
  access to OSPI0. `aen-power-stop` enters STOP or STANDBY, and
  `aen-power-domains` holds the reset for 5 s.
- **Do not use OSPI0 from an M55 program while Linux runs,** also not for the NOR
  flash: the HyperRAM is on the same controller. `aen-ospi-regcheck` and
  `aen-power-domains` set the controller up again when they start.
- **The camera and the NPU have no memory in this device tree.** Both are
  disabled in Linux. The vendor tree sets 3 MiB of SRAM0 aside for the camera,
  and 16 MiB + 384 KiB of the HyperRAM for the Ethos-U85. Both reservations are
  removed. Add them again, outside SRAM0, before you enable one of the two in
  Linux.

**To move a module to this layout,** build BL32 (TF-A), the kernel and the device
tree again, together, and make a new boot package, which holds their hashes. An
image from before #3289 also needs the new root file system. Mixing old and new
images is not supported. The new boot package replaces the whole old one, so read
the section "Flash" below first. When you write the images one by one:

1. Keep the old BL32, kernel, device tree, root file system and boot package.
   They are the way back, and they only work together.
2. Stop Linux.
3. Write BL32 and the root file system, then the kernel, then the device tree, and
   the boot package last, in one session.
4. Do not reset or switch off the module before all of them are written.

**Never use the new device tree with an old kernel:** that kernel puts its data
in SRAM0 and finds no memory there.

**To build the old layout,** in which Linux also uses the on-chip SRAM:

```sh
ALP_A32_LINUX_SRAM=1 scripts/aen_a32/build.sh kernel
```

The kernel finds its RAM through `CONFIG_PHYS_OFFSET`, before it reads the
device tree. `scripts/aen_a32/ram_map.py` stops the build when the two do not
agree, when the device tree still has memory in SRAM0, or when Linux would get
the memory of BL32.

What was measured on the board:

- **Memory:** `MemTotal` is 64528 kB; before it was 55784 kB. `/proc/iomem` shows
  no `System RAM` in the on-chip SRAM.
- **Starts:** 35 of 35 were good: 20 times `reboot -f`, 5 times `reboot` and 10
  cold power cycles. The memory check of BL32 found 0 errors each time. The
  prompt came 2.87 s after a reset with the reset pin.
- **Load:** in 60 minutes Linux hashed 45 MiB of random files 926 times, with 0
  mismatches and no kernel error or warning. For 30 of these minutes a program
  on the M55-HE wrote and checked all 4 MiB of SRAM0: 2587 passes, 0 wrong words.
- **Flash:** after the starts and after the load, the whole MRAM was as written.

| Speed (median) | Linux also in the on-chip SRAM | Linux in the HyperRAM only |
|---|---|---|
| shell loop, 1000000 steps | 31.2 s | 30.93 s |
| `sha256sum` of 8 MiB | 0.68 s | 0.68 s |
| 200 process starts | 0.41 s | 0.43 s (1.05 times, the slowest of all tests) |

The old layout probably ran user programs from the HyperRAM already. So these
numbers mainly show what it costs to move the kernel, not how fast a program runs
in the HyperRAM compared with the on-chip SRAM.

### Restart from Linux

> **Tested on one E1M-AEN803** (2026-12-28), with BL32, root file system and
> boot package written to MRAM. `reboot` and `reboot -f` restarted the module
> 10 out of 10 times each. Every time Linux came back and both M55 cores had
> been reset. `halt` and `poweroff` stopped Linux without a restart, and the
> M55 cores were not reset. A kernel panic with `kernel.panic` set to 1
> restarted the module (one run). No other module was tested.
>
> From `reboot` to the prompt it takes 3.8 s, from `reboot -f` 1.8 s.

Linux asks BL32 for the restart (PSCI `SYSTEM_RESET`), and BL32 asks the Secure
Enclave to restart the chip.

| In Linux | What it does with this BL32 |
|---|---|
| `reboot` | ends all programs, unmounts the file systems and restarts the chip after about 2 s |
| `reboot -f` | restarts the chip at once, without ending the programs first |
| kernel panic | restarts the chip after `N` seconds if `panic=N` is on the kernel command line, also during a `reboot` or `halt`. Without it, Linux stops, as before |
| `echo b > /proc/sysrq-trigger` | not in this kernel (`CONFIG_MAGIC_SYSRQ` is off). With that option it restarts the chip |
| `halt`, `halt -f` | stops Linux. The chip does not restart; press reset or switch the power off and on |
| `poweroff`, `poweroff -f` | the same as `halt`. This module cannot switch itself off, so `/sbin/poweroff` is a small script that calls `halt` |

`halt -f` was tried once on the board. `poweroff -f` was tried only on a PC, in
an emulator, up to the request to the kernel. The SysRq row, `panic=N` on the command line and a panic
during a `reboot` or `halt` come from the source code.

**Do not ask the kernel for a real power-off,** for example with `kill -USR2 1`,
`busybox poweroff` or a call from your own program. BL32 returns from this
request without any effect. From the source code, this happens next:

- **`kill -USR2 1` and `busybox poweroff`:** process 1 ends and the kernel
  panics. With `panic=N` the chip then restarts.
- **`busybox poweroff -f` and a call from another program:** Linux goes on half
  stopped, and a later `reboot` waits for ever.

Before #3289 `reboot`, `halt` and `poweroff` without `-f` did nothing, because
process 1 was a shell.

**To get this on a module that already runs this Linux,** write a new BL32, a
new root file system and a new boot package, which holds their hashes. The new
boot package replaces the whole old one, so read the section
"Flash" below first.

- **The M55 programs restart too, without a warning.** Bring motors and other
  outputs to a safe state first. A program that was loaded into RAM is lost;
  the cores start what the boot package lists.
- **Do not restart during a flash write.** Linux does not know when an M55
  program or a tool writes to MRAM or external flash. The restart can cut that
  write and leave damaged data.
- **Keep UART5 and its clock on.** BL32 prints to the console before it sends
  the request, and it waits for the UART without a limit. A product whose Linux
  turns UART5 or its clock off can hang there, and the chip does not restart.
- **If the Secure Enclave does not react,** BL32 repeats the request every
  second and prints this on the console after about 15 s. The A32 does not
  return to Linux:

  ```text
  ERROR:   The Secure Enclave did not restart the chip. Still trying; press reset or switch the power off and on.
  ```

**To turn it off,** for a product where Linux must not restart the M55 cores,
build BL32 with `ALP_A32_REBOOT=0`:

```sh
ALP_A32_REBOOT=0 scripts/aen_a32/build.sh tfa
```

A restart from Linux then ends with `Reboot failed -- System halted`, as before.
This only removes the BL32 call. It does not protect the mailbox: a root user
in Linux can still write to it.

BL32 puts the request into the 4 KiB page at `0x027fe000`, which the device
tree keeps out of the Linux RAM.

## Where each part comes from

| Part | Source | Where the patch lives |
|---|---|---|
| TF-A | `alifsemi/trusted-firmware-a_alif` branch `alif_lts-v2.10.8` @ `59a39e0` | restart from Linux: this repo, `firmware/aen-a32-linux/tfa/`, applied first. Board support: **alp-sdk-internal** (`vendors/alif-ensemble/e1m-aen-a32/patches/tfa/`); BL32 cannot be built without that checkout |
| Kernel | `alifsemi/linux_alif` branch `v6.12-dev` @ `8441e327d`, `devkit_e8_unicore_defconfig` | this repo: `firmware/aen-a32-linux/linux/`: two patches with the carrier device trees (GPL), `alp-aen-a32.cfg` and `alp-hyperram-only.cfg` |
| Rootfs | busybox 1.36.1 (sha256 pinned in `pins.env`) | this repo: `firmware/aen-a32-linux/rootfs/` (config, `/init`, `inittab`, `rcS`, `poweroff`) |
| ATOC config | generated | `scripts/aen_a32/gen_atoc.py` |

### TF-A HyperRAM init (#1970)

The internal TF-A patch adds a HyperBus driver for the Infineon `S80KS5122` on OSPI0
SS0 (TF-A had none for it) plus the UART5 console knobs. Settings that
matter, all bench-proven:

- XIP window armed the way Alif's DFP does it, read data strobe delay
  `0x0B0B`.
- **XIP `CTRLR0.DFS = 16`, not Alif's 32.** With DFS=32 plus
  `XIP_WRITE_CTRL.DFS_HC`, every byte or halfword write whose address has
  bit 1 set lands 2 bytes low (word writes and all reads are fine, so word
  tests pass). Linux then fails its first zlib inflate
  (`cramfs: Error -3 while decompressing!`). The mode is fixed at boot: data
  written under one DFS reads halfword-swapped under the other. A sub-word
  write check in the boot probe catches a regression.
- `CR0` is written once at boot (`0x8F2D`) after the part is identified.
- `ALP_HYPERRAM_DIAG_ONLY=0` arms XIP; the default `1` only identifies the
  part. With `ALP_HYPERRAM_EN` set, BL32 panics if the part does not answer or
  fails its memory test.
- BL32 maps `0xA1000000..0xA1FFFFFF` cacheable (A32 cached-access test).

The M55-HE can reach the OSPI0 controller at `0x83000000` too, once its clock is
on; without the clock a write there ends in an imprecise BusFault.
`aen-ospi-regcheck` ran this way on the E1M-AEN803. So an M55 program can disturb
the HyperRAM while Linux runs.

## Build

Host: Linux, git, make, host `gcc`, `curl`, Python 3, `fakeroot`,
`mkfs.cramfs` (util-linux), and the **alp-sdk-internal checkout** for BL32
(`ALP_SDK_INTERNAL=<path>`, default `../alp-sdk-internal`; the `tfa` stage
fails with a clear message without it).

- TF-A: `arm-zephyr-eabi-` (Zephyr SDK 1.x, override `TFA_CROSS`).
- Kernel and busybox: `arm-none-linux-gnueabihf-` (Arm GNU Toolchain
  13.3.rel1, override `LINUX_CROSS`); the kernel build also needs
  `flex bison libelf-dev libssl-dev`.

```sh
export ALP_AEN_A32_HW=aen803-r2-ckfix        # or aen803-r3 (unverified)
scripts/aen_a32/build.sh all                 # or: tfa | kernel | rootfs | atoc
```

Output (default `build/aen-a32-linux/`): `images/{bl32-hr.bin,
aen-evk-hr-dtb.bin,xipImage.bin,aen-rootfs.bin}`, `e1m-aen-evk-linux-hr.json`,
`SHA256SUMS`. `TFA_SRC` / `LINUX_SRC` point at existing clones (copied, never
modified) instead of fetching.

The root file system has the sha256 `c69f9e43...` since #3289, with the cramfs
ownership fixed to 1000:1000 with `fakeroot`. The bench-proven one was
`b346190a...`; only `/init`, `/etc/init.d/rcS` and `/sbin/poweroff` differ.

Reproducible against the bench-proven images (2026-12-15): the rootfs before
#3289, the DTB (SETOOLS pads it to 36464 bytes) and the ATOC JSON. `xipImage.bin`
was byte-identical too (the proven file is it plus 3 zero bytes of SETOOLS
padding) when built with the proven banner identity, but it differs since
#3275 because the flash window is smaller. The kernel and the DTB with Linux in
the HyperRAM only are new; these comparisons are for `ALP_A32_LINUX_SRAM=1`.
`bl32-hr.bin` differed only in
the `Built : <time>, <date>` banner (set `SOURCE_DATE_EPOCH` to fix that), and
differs in code since #3289. It must stay below the device tree at
`0x80010000`; the build stops if it does not. The kernel build identity defaults to
`alp@alp`, which only changes the banner text; export `KBUILD_BUILD_USER` and
`KBUILD_BUILD_HOST` to change it. The proven-banner values and the exact
hashes are in the internal repository.

The kernel banner is compiled with an empty build number and date, so
`KBUILD_BUILD_VERSION`/`_TIMESTAMP` must stay unset; `build.sh` pins the
final `#3 ... Sat Sep  5 14:50:58 UTC 2026` through `.version` and a `date`
shim instead.

## Flash

SETOOLS (`app-gen-toc`, `app-write-mram`) is license-gated and not
redistributed; get it from Alif (`SETOOLS_DIR`, see
`scripts/bench/aen/README.md`). **Use Flow A
over the SE-UART** ([aen-bench-bringup.md](aen-bench-bringup.md)); it goes
through the Secure Enclave, so no core has to be halted. On a board with no
SE-UART, Flow D (the J-Link Alif MRAM loader) writes the same images; halt the
A32 first, because it executes `xipImage` in place from MRAM.

```sh
cd "$SETOOLS_DIR"
cp <out>/images/*.bin build/images/
cp <out>/e1m-aen-evk-linux-hr.json build/config/
./app-gen-toc -f build/config/e1m-aen-evk-linux-hr.json
python3 <alp-sdk>/scripts/aen_atoc.py --package-map build/app-package-map.txt &&
  ./app-write-mram -c "$SE_UART" -p   # y at the revision prompt; ~4 min
```

The `aen_atoc.py` line checks that the finished boot package starts at or above
`0x80578000`. Do not write a package that it rejects.

**This replaces the whole ATOC.** `app-write-mram -p` writes one package: the
`HP_APP`/`HE_APP` slots become Alif's M55 stubs and any application that was
resident (an M55 app, an earlier A32 chain) is delisted, with no warning from
the SE. Before flashing, record the resident table
(`maintenance -opt gettoc`, as `scripts/bench/aen/flash-run.sh` does through
`bench_atoc_replace_guard`) and keep that application's build outputs. To go
back, re-flash the previous application with its own flow (for example
`REPLACE_ATOC=1 scripts/bench/aen/flash-run.sh ...`); that rewrites the ATOC
and the M55 slots from that application's images. The A32 chain's MRAM
(`0x80002000` to the boot table) is only freed by that rewrite, not erased.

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
firmware`, a `Normal` zone from `0xa0000000` to `0xa3ffffff` and an empty
HighMem zone, `physmap platform flash device: [mem 0x80380000-0x8047ffff]` and
a shell. `MemTotal` in `/proc/meminfo` is 64528 kB. An image with `ALP_A32_LINUX_SRAM=1` has a HighMem zone to
`0xa3ffffff` and `MemTotal: 55784 kB`. The SE boot table
(`gettoc`) lists `BOOTLOAD` as `u VB` and `A32_APP` as `u V`.

## Not covered

No Yocto `MACHINE` yet (`e1m-aen*-a32` stay placeholders; see
`meta-alp-sdk/README.md`). Modules without the clock-pair correction are
unsupported: a variant without the HyperRAM would need a separate DTB and
`ALP_HYPERRAM_EN=0`, and is not built here. R3 is not built or verified, and
the signal integrity of the rework is not characterised beyond a 100 MHz
baud.
