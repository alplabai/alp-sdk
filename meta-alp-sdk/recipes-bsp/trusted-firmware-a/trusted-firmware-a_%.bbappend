# meta-alp-sdk: inject the E1M-V2N SoM's custom LPDDR4X DDR init into
# BL2 for the Renesas TF-A (trusted-firmware-a) build.
#
# The ONLY ALP-custom bootloader content is the BL2 DDR parameters: the
# `alp` LPDDR4X config (L4X.R2W32X16D16S32.ADEE) generated from the SoM's
# memory layout via Renesas gen_tool v3.0.2 / AN R01AN7349 -- the
# rzv2n-family default (8 GB), applied to the 8 GB e1m-v2n102-a55/
# e1m-v2m102-a55 (and their x105 twins). The 4 GB SKUs -- E1M-V2N101/V2M101
# (maintainer decision 2026-12-18: they ship the same 4 GB LPDDR4 part as the
# x103s, #2991), E1M-V2N103/V2M103 and the N48 twins x104/x106 -- need the
# 2-rank/8 Gb-per-channel sibling config (L4X.R2W32X16D8S32.ADEE) instead
# (bench-proven on x103 2026-09-24), selected below via ALP_TFA_DDR_SRC.
# Not yet boot-tested on a V2x101 module.
#
# DECIDED + APPLIED (maintainer, 2026-09-24): meta-rz-drpai's DDR
# MC-arbitration register patch (0000-ddr_param_def_lpddr4-rzv2n_1.patch:
# param_setup_mc 0x0134/0x0135/0x0178/0x017f/0x0181/0x02cd/0x02cf/0x02d0) is
# folded into BOTH ddr_param_def_lpddr4-alp*.c files below (alp-sdk-internal
# @9f88a4d) -- our do_compile:prepend replaces the WHOLE file after do_patch
# has applied that vendor patch, so on any DRP-AI-enabled build our file was
# silently discarding those arbitration tweaks before this. The 8 values are
# density-independent (identical across D16S32/D8S32, confirmed) and don't
# collide with the D8 range regs (0x012f-0x0133) or tRFC rows (0x0046-0x0060).
# param_phyinit_2d_dat1[15] is untouched by the drpai patch (confirmed: that
# patch has no hunk on param_phyinit_2d_dat1 at all) -- left at the ALP value
# (0x0100) per the maintainer's call. Rebuilt from the committed SHA on
# alplab-gw (e1m-v2m103-a55 BL2, e1m-v2n101-a55 TF-A) and confirmed via the
# built bl2.bin that all 8 entries carry the folded-in values. See
# alp-sdk-internal docs/bootloader-equivalence-verdict.md
# (DRP-AI-ARBITRATION-FOLD-IN entry) for the full table. NOT YET
# silicon-verified -- needs a cold-boot DDR training pass, memtester, and a
# DRP-AI inference run on the bench.
#
# Everything else (BL31 + U-Boot/FIP, PLAT=v2n BOARD=evk_1, the PMIC-removal +
# ether-setting U-Boot patches) is STOCK Renesas BSP.
#
# This bbappend drops the alp DDR param file over the stock v2n one before
# compile. Validated artifact: BL2 brings DDR up to 7.9 GiB and boots
# BL31+U-Boot on the e1m-x + v2n-m1 board (TFA SRCREV 4092464, the rev this
# recipe already pins for rzv2n-family).
#
# PUBLIC / PRIVATE SPLIT: this bbappend (the recipe logic) is PUBLIC -- it is
# not sensitive. The DDR param SOURCES (ddr_param_def_lpddr4-alp.c and
# ddr_param_def_lpddr4-alp-d8s32.c) are Renesas-gen_tool-derived,
# SoM-hardware-specific config and are NOT in this public repo. They are
# supplied at build time by the private `alp-sdk-internal/meta-alp-sdk`
# overlay (rsync'd onto this public layer tree -- see that repo's
# conf/bblayers-overlay.md), which carries both files in this recipe's ${PN}
# dir so the SRC_URI below resolves them via FILESEXTRAPATHS. A public-only
# build (without the overlay) fails at do_fetch -- SRC_URI can't resolve a
# file:// entry absent from every layer's FILESEXTRAPATHS -- not in the
# do_compile:prepend bbfatal below, which only fires in the narrower case
# where the file exists but do_fetch/do_unpack somehow didn't place it in
# ${WORKDIR}. The prebuilt bl2/fip likewise live in alp-sdk-internal
# (production-flashed onto the SoM xSPI by ALP; the customer's normal flow
# never rebuilds the bootloader).
#
# STATUS: the DDR-param file swap is now confirmed through bitbake (2026-09-24,
# alplab-gw): the installed source is byte-identical to the intended
# ddr_param_def_lpddr4-alp*.c and BL2/FIP/u-boot compile clean for
# e1m-v2n103-a55/e1m-v2m103-a55 (D8S32) and e1m-v2m101-a55 (byte-identical
# to the intended ALP D16S32 file). It was NOT actually running before this --
# do_configure is [noexec] in meta-arm's trusted-firmware-a.inc, so the old
# do_configure:append hook below was silently skipped by every prior bitbake
# build; see do_compile:prepend below for the fix. Bench-boot of a
# bitbake-produced FIP is still pending -- the 7.9 GiB DDR bring-up + boot
# proof above is from the manual FIP flow, which never went through this task.

FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

# DDR param source file: 4 GB/D8S32 for the 4 GB SKUs (x101/x103 and their N48
# twins x104/x106), 8 GB/D16S32 for the rest (x102/x105).
#
# OVERRIDE-PRECEDENCE HAZARD (read before adding an ALP_TFA_DDR_SRC override):
# bitbake resolves multiple matching plain overrides by OVERRIDES rank -- the
# rightmost-listed wins -- and e1m-v2n101-a55/e1m-v2m101-a55 appear in the
# MACHINEOVERRIDES chain of EVERY V2x102/x103/x105 MACHINE, to the RIGHT of
# their own names (e.g. e1m-v2n102-a55.conf sets
# `MACHINEOVERRIDES =. "e1m-v2n102-a55:e1m-v2n102:e1m-v2n101-a55:e1m-v2n101:"`).
# An `ALP_TFA_DDR_SRC:e1m-v2n101-a55` line would therefore hand the 4 GB
# file to the 8 GB x102 and outrank the x103 lines. So the x101/x104 choice is
# a plain MACHINE string compare (immune to OVERRIDES rank), and
# do_compile:prepend below asserts the resolved value per MACHINE.
ALP_TFA_DDR_SRC ?= "${@'ddr_param_def_lpddr4-alp-d8s32.c' if d.getVar('MACHINE') in ('e1m-v2n101-a55', 'e1m-v2m101-a55', 'e1m-v2n104-a55', 'e1m-v2m104-a55') else 'ddr_param_def_lpddr4-alp.c'}"
ALP_TFA_DDR_SRC:e1m-v2n103-a55 = "ddr_param_def_lpddr4-alp-d8s32.c"
ALP_TFA_DDR_SRC:e1m-v2m103-a55 = "ddr_param_def_lpddr4-alp-d8s32.c"

SRC_URI:append:rzv2n-family = " file://${ALP_TFA_DDR_SRC}"

# BL2 boots the on-module Cortex-M33 from the xSPI M33 slot (0x200000 =
# mtd1 offset 0x1a0000; raw image = 0x3000 zero pad + zephyr.bin, entry
# 0x08003000). Without this BL2 never releases the CM33, so no Zephyr
# CM33 app runs on a production module (#2354). See
# docs/rzv2n-m33-secure-boot.md.
SRC_URI:append:rzv2n-family = " file://0001-rzv2n-boot-the-CM33-from-xSPI.patch"

# The vendor BL22 source follows the boot device: under eMMC/eSD boot BL2
# read the CM33 image from byte 0x200000 of the eMMC boot partition / card,
# which nothing writes, so the CM33 never ran under DSW1 mode 1 (#2658).
# 0002 reads it from the xSPI slot in every boot mode. Build-verified only.
SRC_URI:append:rzv2n-family = " file://0002-rzv2n-read-the-CM33-image-from-xSPI-in-every-boot-mode.patch"

# Reproducible / traceable BL2+BL31 version string.  TF-A's Makefile
# derives BUILD_STRING from `git describe --always --dirty --tags` when
# it is unset, which on our build is ALWAYS "-dirty": do_compile:prepend
# overwrites the tracked ddr_param_def_lpddr4.c (below), so the TF-A
# source tree is intentionally modified at build time.  The result was
# a permanently "-dirty" boot banner ("v2.10.5(release):4092464-dirty")
# that also leaked the upstream short SHA.  Pin BUILD_STRING to a clean,
# deterministic ALP id instead.  The per-SKU release pipeline overrides
# ALP_TFA_BUILD_STRING with the signed-bundle version for full
# traceability; the default just guarantees no "-dirty" / no SHA leak.
ALP_TFA_BUILD_STRING ?= "alp"
# Single-quote so a release-pipeline override reaches make as one arg
# (oe_runmake word-splits EXTRA_OEMAKE on whitespace).  The release
# version is schema-locked to a whitespace-free token (som-X.Y.Z), so
# the default is safe regardless; the quote is defensive.
EXTRA_OEMAKE:append:rzv2n-family = " BUILD_STRING='${ALP_TFA_BUILD_STRING}'"

# Path of the stock DDR param file inside the TF-A source tree.
ALP_TFA_DDR_DST ?= "plat/renesas/rz/soc/v2n/drivers/ddr/ddr_param_def_lpddr4.c"

# Hooked onto do_compile, NOT do_configure: meta-arm's trusted-firmware-a.inc
# sets `do_configure[noexec] = "1"` (TF-A's build is plain make, no separate
# configure step), so a `do_configure:append` function body is added but NEVER
# EXECUTED -- bitbake skips a noexec task's body entirely, satisfying its
# dependents without running it. See the STATUS block near the top of this
# file for the history: this used to be a do_configure:append and was
# consequently a silent no-op for every bitbake build to date. do_compile is
# not noexec (it runs the actual `make`), so prepending here runs before BL2
# compiles, same ordering intent as the old do_configure hook.
do_compile:prepend:rzv2n-family() {
    if [ -f "${WORKDIR}/${ALP_TFA_DDR_SRC}" ]; then
        install -m 0644 "${WORKDIR}/${ALP_TFA_DDR_SRC}" \
            "${S}/${ALP_TFA_DDR_DST}"
        bbnote "meta-alp-sdk: installed alp LPDDR4X DDR params (${ALP_TFA_DDR_SRC}) into BL2"
    else
        bbfatal "meta-alp-sdk: ${ALP_TFA_DDR_SRC} missing -- supply it via the private alp-sdk-internal/meta-alp-sdk overlay (recipes-bsp/trusted-firmware-a/trusted-firmware-a/)"
    fi

    # Assert the override-precedence hazard documented above ALP_TFA_DDR_SRC
    # never put a MACHINE on the wrong-size file (4 GB SKUs on the 8 GB file
    # or the 8 GB x102/x105 on the 4 GB one) -- fails the build instead of
    # shipping the wrong DDR size silently.
    case "${MACHINE}" in
        e1m-v2n101-a55|e1m-v2m101-a55|e1m-v2n104-a55|e1m-v2m104-a55|e1m-v2n103-a55|e1m-v2m103-a55|e1m-v2n106-a55|e1m-v2m106-a55)
            if [ "${ALP_TFA_DDR_SRC}" != "ddr_param_def_lpddr4-alp-d8s32.c" ]; then
                bbfatal "meta-alp-sdk: ALP_TFA_DDR_SRC resolved to '${ALP_TFA_DDR_SRC}' for MACHINE=${MACHINE} -- expected ddr_param_def_lpddr4-alp-d8s32.c (4 GB part). See the comment above ALP_TFA_DDR_SRC."
            fi
            ;;
        e1m-v2n102-a55|e1m-v2m102-a55|e1m-v2n105-a55|e1m-v2m105-a55)
            if [ "${ALP_TFA_DDR_SRC}" != "ddr_param_def_lpddr4-alp.c" ]; then
                bbfatal "meta-alp-sdk: ALP_TFA_DDR_SRC resolved to '${ALP_TFA_DDR_SRC}' for MACHINE=${MACHINE} -- expected ddr_param_def_lpddr4-alp.c (8 GB part). See the comment above ALP_TFA_DDR_SRC."
            fi
            ;;
    esac
}

# ---- Alif Ensemble console UART knobs (#1979) ----
#
# Alif's TF-A port (a SEPARATE upstream from the Renesas one above --
# both happen to share PN=trusted-firmware-a, which is why this single
# bbappend file matches both) hardcodes its BL32 console to the Alif
# DevKit's UART2 in two places that must move together: the register
# base and the console pinmux. alif-console-uart-build-knobs.patch
# (this recipe's ${PN} dir) replaces both hardcoded values with
# #ifndef-guarded macros defaulting to the unmodified DevKit UART2, so
# an unset build is byte-identical. Verified by `patch -p1 --dry-run`
# and `git apply --check` against the real upstream source
# (alifsemi/trusted-firmware-a_alif, branch alif_lts-v2.10.8) -- not
# yet bench-verified on real E1M-AEN801 silicon.
#
# Applied to BOTH e1m-aen801 (E8) and e1m-aen701 (E7): they are the
# same AEN carrier PCB (metadata/pinmux/aen.yaml,
# metadata/e1m_modules/aen/from-alif.tsv both route SoC UART5 to
# F2/G2 = P3_5/P3_4 with no per-SKU variant) and both build TF-A via
# the shared PLAT=devkit_e7 plat directory this patch touches. The two
# MACHINEs have no common MACHINEOVERRIDES tag other than the
# repo-wide `e1m`, so the knobs are duplicated per-override below rather than
# hung off a shared override.
#
# INERT TODAY: neither MACHINE=e1m-aen801-a32 nor e1m-aen701-a32 parses
# (see the header of e1m-aen801-a32.conf -- no public Scarthgap
# meta-alif-ensemble/devkit-e8.conf exists yet, #1968 #1971), so the
# lines below never fire and cannot affect the working rzv2n-family
# (Renesas) TF-A build above, which shares this recipe's PN but is
# gated on a disjoint override. Once an Alif Scarthgap TF-A recipe is
# wired for e1m-aen801/e1m-aen701, this patch and its knobs activate
# with no further changes needed here -- confirm PN is still
# trusted-firmware-a and TF-A_EXTRA_OPTIONS is still the passthrough
# var (both were true on the devkit-ex-b0-branch recipe used to
# validate this patch during #1979's bring-up) before relying on that.
SRC_URI:append:e1m-aen801 = " file://alif-console-uart-build-knobs.patch"
SRC_URI:append:e1m-aen701 = " file://alif-console-uart-build-knobs.patch"

# E1M-AEN801/E1M-AEN701 EVK routes SoC UART5 (P3_4/P3_5, alternate
# function 2) to its console header; UART2 (the Alif DevKit default)
# is not brought out. Verified during the 2026-09-05 E8 A32 Linux
# bring-up (#1972) by disassembly of a locally-patched build -- the
# two pinconf_set() call sites loaded r0=3 r1=4 r2=2 / r0=3 r1=5 r2=2,
# and 4901d000 (UART5) appeared in the image while 4901a000 (UART2)
# did not. E1M-AEN701 shares the same carrier routing (same PCB, same
# pinmux table) but this exact base has not itself been disassembled
# on an E7 build -- flag any discrepancy found during E7 bring-up.
TF-A_EXTRA_OPTIONS:append:e1m-aen801 = " \
    ALIF_CONSOLE_UART_BASE=0x4901D000 \
    ALIF_CONSOLE_RX_PORT=PORT_3 ALIF_CONSOLE_RX_PIN=PIN_4 \
    ALIF_CONSOLE_TX_PORT=PORT_3 ALIF_CONSOLE_TX_PIN=PIN_5 \
    ALIF_CONSOLE_PIN_FUNC=PINMUX_ALTERNATE_FUNCTION_2 \
"
TF-A_EXTRA_OPTIONS:append:e1m-aen701 = " \
    ALIF_CONSOLE_UART_BASE=0x4901D000 \
    ALIF_CONSOLE_RX_PORT=PORT_3 ALIF_CONSOLE_RX_PIN=PIN_4 \
    ALIF_CONSOLE_TX_PORT=PORT_3 ALIF_CONSOLE_TX_PIN=PIN_5 \
    ALIF_CONSOLE_PIN_FUNC=PINMUX_ALTERNATE_FUNCTION_2 \
"

# Dev-only: non-secure access to CM33 SRAM (decision Q53).  BL2 loads the CM33
# image into SRAM 0/1, which TZC-400 leaves secure-only; with "1" the patch
# below also admits non-secure masters so Linux remoteproc can stop/reload the
# CM33 (ALP_V2N_REMOTEPROC = "1").  WARNING: any Linux root process can then
# rewrite CM33 code memory -- NEVER in production (alp-image-prod refuses it).
# Default "0" applies no patch and passes no flag: the build is unchanged.
ALP_V2N_CM33_SRAM_NS ??= "0"
SRC_URI:append:rzv2n-family = "${@' file://0003-rzv2n-optional-non-secure-access-to-CM33-SRAM.patch' if d.getVar('ALP_V2N_CM33_SRAM_NS') == '1' else ''}"
EXTRA_OEMAKE:append:rzv2n-family = "${@' ALP_CM33_SRAM_NS=1' if d.getVar('ALP_V2N_CM33_SRAM_NS') == '1' else ''}"

# A local.conf that sets the flag gets the open-SRAM TF-A with nothing else to
# say so (only alp-image-prod checks it), so make every such build say it.
python () {
    if d.getVar('ALP_V2N_CM33_SRAM_NS') == '1' and 'rzv2n-family' in (d.getVar('OVERRIDES') or '').split(':'):
        bb.warn("ALP_V2N_CM33_SRAM_NS=1: this TF-A lets any non-secure master (any Linux root process) rewrite CM33 code memory. Dev builds only; alp-image-prod refuses it.")
}
