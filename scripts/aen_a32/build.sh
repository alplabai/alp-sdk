#!/usr/bin/env bash
# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
#
# Linux-side build helper: AEN A32 Linux boot chain (#1972, #1970). Needs
# git, make, a cross toolchain and util-linux mkfs.cramfs; no Windows
# equivalent by design (the flash side needs the Linux-only Alif SETOOLS).
#
# Builds the four MRAM images of the silicon-proven chain from pinned
# upstreams plus the patches in firmware/aen-a32-linux/, then writes the
# ATOC config. See docs/aen-a32-linux.md.
#
#   scripts/aen_a32/build.sh [tfa|kernel|rootfs|atoc|all]   (default: all)
#
# HARDWARE GATE. The chain enables the 64 MiB HyperRAM at 0xa0000000 as
# Linux System RAM. That only works on an E1M-AEN803 whose OSPI0 clock
# pair is corrected: a 2626-R2 with R17/R18 crossed (and R12 removed), or
# the R3 PCB. On an unreworked module the kernel runs off the HyperRAM and
# hangs/panics. So the build refuses unless you state which board it is for:
#
#   ALP_AEN_A32_HW=aen803-r17r18   # reworked 2626-R2
#   ALP_AEN_A32_HW=aen803-r3       # R3 PCB
#
# Environment (all optional except ALP_AEN_A32_HW):
#   OUT_DIR          output dir (default: build/aen-a32-linux under the repo)
#   WORK_DIR         source checkouts (default: $OUT_DIR/src)
#   TFA_CROSS        TF-A cross prefix (default arm-zephyr-eabi-; Zephyr SDK 1.x)
#   LINUX_CROSS      kernel/busybox prefix (default arm-none-linux-gnueabihf-;
#                    Arm GNU Toolchain 13.3.rel1)
#   TFA_SRC/LINUX_SRC  use an existing clone instead of fetching (it is
#                    reset to the pinned commit in a private worktree copy)
#   JOBS             make -j (default nproc)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
FW="$REPO/firmware/aen-a32-linux"
# shellcheck source=/dev/null
source "$FW/pins.env"

OUT_DIR="${OUT_DIR:-$REPO/build/aen-a32-linux}"
WORK_DIR="${WORK_DIR:-$OUT_DIR/src}"
TFA_CROSS="${TFA_CROSS:-arm-zephyr-eabi-}"
LINUX_CROSS="${LINUX_CROSS:-arm-none-linux-gnueabihf-}"
JOBS="${JOBS:-$(nproc)}"
IMG="$OUT_DIR/images"

die() { echo "aen-a32: $*" >&2; exit 1; }

gate() {
	case "${ALP_AEN_A32_HW:-}" in
	aen803-r17r18 | aen803-r3) ;;
	*)
		die "refusing to build: set ALP_AEN_A32_HW=aen803-r17r18 (E1M-AEN803 2626-R2 with R17/R18 crossed and R12 removed) or aen803-r3 (R3 PCB). This chain runs Linux from the OSPI0 HyperRAM, which needs the corrected clock pair; on any other module it will not boot. See docs/aen-a32-linux.md."
		;;
	esac
}

# fetch <repo> <sha> <dir>: shallow checkout of one commit.
fetch() {
	local repo="$1" sha="$2" dir="$3"
	if [ ! -d "$dir/.git" ]; then
		mkdir -p "$dir"
		git -C "$dir" init -q
		git -C "$dir" remote add origin "$repo"
	fi
	git -C "$dir" cat-file -e "$sha^{commit}" 2>/dev/null ||
		git -C "$dir" fetch -q --depth 1 origin "$sha"
	git -C "$dir" checkout -q -f "$sha"
	git -C "$dir" clean -q -fdx
}

# source_tree <name> <repo> <sha> <override-var-value>
source_tree() {
	local name="$1" repo="$2" sha="$3" have="${4:-}" dir="$WORK_DIR/$1"
	if [ -n "$have" ]; then
		# Private copy so the caller's clone is never reset or dirtied.
		rm -rf "$dir"
		mkdir -p "$WORK_DIR"
		git clone -q --no-checkout "$have" "$dir"
		git -C "$dir" checkout -q -f "$sha" 2>/dev/null ||
			die "$have does not contain $sha"
	else
		mkdir -p "$WORK_DIR"
		fetch "$repo" "$sha" "$dir"
	fi
	echo "$dir"
}

apply_patches() {
	local dir="$1" pdir="$2" p
	git -C "$dir" -c user.name="Alp Lab AB" -c user.email="noreply@alplab.ai" \
		am -q --no-gpg-sign "$pdir"/*.patch || die "patch apply failed in $dir"
}

build_tfa() {
	local dir
	dir="$(source_tree tfa "$TFA_REPO" "$TFA_BASE" "${TFA_SRC:-}")"
	apply_patches "$dir" "$FW/tfa"
	# Bench-proven BL32 (2026-12-15, E1M-AEN803 2026W36-0003). Knob notes:
	#  - ARM_LINUX_KERNEL_AS_BL33 + ARM_PRELOADED_DTB_BASE: BL32 jumps into
	#    the XIP kernel with the DTB pointer in r2; without them no boot.
	#  - UART5 console on P3_4/P3_5 alt func 2 (the E1M EVK carrier).
	#  - ALP_HYPERRAM_DIAG_ONLY=0 arms the HyperRAM XIP window and
	#    ALP_HYPERRAM_QUICK=1 skips the clock-pair diagnostics: both are
	#    only valid on a module with the corrected OSPI0 clock pair (gate()).
	#  - ISSI_FLASH_EN=0: the NOR is not used by this chain.
	#  - DEBUG=1 + BUILD_STRING pinned: the proven image is a debug build;
	#    the string is fixed so the binary does not depend on git state.
	make -C "$dir" -j"$JOBS" CROSS_COMPILE="$TFA_CROSS" ARCH=aarch32 \
		PLAT=devkit_e7 DEBUG=1 BUILD_STRING=alp-aen-a32 ALIF_SOC_E8=1 \
		ALIF_BL32_XIP_BASE="$MRAM_BL32" \
		ALIF_TRUSTED_SRAM_BASE="$TRUSTED_SRAM_BASE" \
		PRELOADED_BL33_BASE="$MRAM_XIPIMAGE" \
		ARM_LINUX_KERNEL_AS_BL33=1 ARM_PRELOADED_DTB_BASE="$MRAM_DTB" \
		ALIF_CONSOLE_UART_BASE=0x4901D000 \
		ALIF_CONSOLE_RX_PORT=PORT_3 ALIF_CONSOLE_RX_PIN=PIN_4 \
		ALIF_CONSOLE_TX_PORT=PORT_3 ALIF_CONSOLE_TX_PIN=PIN_5 \
		ALIF_CONSOLE_PIN_FUNC=PINMUX_ALTERNATE_FUNCTION_2 \
		ALP_HYPERRAM_EN=1 ALP_HYPERRAM_DIAG_ONLY=0 ALP_HYPERRAM_QUICK=1 \
		ISSI_FLASH_EN=0 bl32
	mkdir -p "$IMG"
	cp "$dir/build/devkit_e7/debug/bl32.bin" "$IMG/bl32-hr.bin"
}

build_kernel() {
	local dir o
	dir="$(source_tree linux "$LINUX_REPO" "$LINUX_BASE" "${LINUX_SRC:-}")"
	apply_patches "$dir" "$FW/linux"
	o="$OUT_DIR/linux-build"
	mkdir -p "$o"
	local mk=(make -C "$dir" O="$o" ARCH=arm CROSS_COMPILE="$LINUX_CROSS")
	"${mk[@]}" devkit_e8_unicore_defconfig
	(cd "$o" && "$dir/scripts/kconfig/merge_config.sh" -m -O "$o" .config \
		"$FW/linux/alp-aen-a32.cfg" >/dev/null)
	"${mk[@]}" olddefconfig
	# Reproducibility. linux_banner is compiled with a temporary UTS_VERSION
	# ("# PREEMPT ", no number, no date), so KBUILD_BUILD_VERSION/_TIMESTAMP
	# must NOT be set or the banner grows and the whole XIP image shifts.
	# The final UTS_VERSION ("#3 PREEMPT <date>") comes from .version and
	# `date`: pin both ($o/.version = 2 gives #3; a `date` shim on PATH for
	# this make only). Build identity defaults to alp@alp; export
	# KBUILD_BUILD_USER/KBUILD_BUILD_HOST to match another banner.
	local shim
	shim="$(mktemp -d)"
	printf '#!/bin/sh\necho "Sat Sep  5 14:50:58 UTC 2026"\n' >"$shim/date"
	chmod +x "$shim/date"
	echo 2 >"$o/.version"
	PATH="$shim:$PATH" KBUILD_BUILD_USER="${KBUILD_BUILD_USER:-alp}" \
		KBUILD_BUILD_HOST="${KBUILD_BUILD_HOST:-alp}" \
		"${mk[@]}" -j"$JOBS" xipImage dtbs
	rm -rf "$shim"
	mkdir -p "$IMG"
	cp "$o/arch/arm/boot/xipImage" "$IMG/xipImage.bin"
	cp "$o/arch/arm/boot/dts/alif/ensemble/devkit/e1m-aen-evk.dtb" \
		"$IMG/aen-evk-hr-dtb.bin"
	# xipImage must stay below the cramfs window at 0x80380000.
	local sz limit
	sz="$(stat -c %s "$IMG/xipImage.bin")"
	limit=$((MRAM_ROOTFS - MRAM_XIPIMAGE))
	[ "$sz" -le "$limit" ] || die "xipImage is $sz bytes, over the $limit-byte slot"
}

build_rootfs() {
	local tb="$WORK_DIR/busybox-$BUSYBOX_VERSION.tar.bz2" bb="$WORK_DIR/busybox" root="$OUT_DIR/rootfs"
	mkdir -p "$WORK_DIR" "$IMG"
	if [ ! -f "$tb" ]; then
		curl -fsSL -o "$tb" "$BUSYBOX_URL"
	fi
	echo "$BUSYBOX_SHA256  $tb" | sha256sum -c - >/dev/null || die "busybox tarball sha256 mismatch"
	rm -rf "$bb" "$root"
	mkdir -p "$bb" "$root"
	tar -xf "$tb" -C "$bb" --strip-components=1
	cp "$FW/rootfs/busybox.config" "$bb/.config"
	make -C "$bb" ARCH=arm CROSS_COMPILE="$LINUX_CROSS" oldconfig </dev/null >/dev/null
	# kconfig stamps the build date into autoconf.h and busybox prints it in
	# its banner; pin it (to the proven image's value) so the output is
	# reproducible.
	sed -i 's/^#define AUTOCONF_TIMESTAMP .*/#define AUTOCONF_TIMESTAMP "2026-09-05 14:34:22 UTC"/' \
		"$bb/include/autoconf.h"
	make -C "$bb" -j"$JOBS" ARCH=arm CROSS_COMPILE="$LINUX_CROSS" CONFIG_PREFIX="$root" install >/dev/null
	mkdir -p "$root"/{dev,proc,root,sys,tmp,etc/init.d}
	install -m 0775 "$FW/rootfs/init" "$root/init"
	install -m 0664 "$FW/rootfs/etc/inittab" "$root/etc/inittab"
	install -m 0775 "$FW/rootfs/etc/init.d/rcS" "$root/etc/init.d/rcS"
	find "$root" -type d -exec chmod 0775 {} +
	# cramfs records uid/gid; fix them to 1000:1000 (the proven image's
	# values) so the bytes do not depend on who builds. Irrelevant to boot
	# (init runs as root).
	fakeroot sh -c 'chown -R 1000:1000 "$1" && mkfs.cramfs -N little "$1" "$2"' \
		sh "$root" "$IMG/aen-rootfs.bin" 2>/dev/null
	local sz
	sz="$(stat -c %s "$IMG/aen-rootfs.bin")"
	[ "$sz" -le "$ROOTFS_SIZE" ] || die "rootfs is $sz bytes, over the $ROOTFS_SIZE-byte slot"
	truncate -s "$ROOTFS_SIZE" "$IMG/aen-rootfs.bin"
}

build_atoc() {
	python3 "$HERE/gen_atoc.py" --hw "$ALP_AEN_A32_HW" --images "$IMG" \
		--out "$OUT_DIR/e1m-aen-evk-linux-hr.json"
	(cd "$IMG" && sha256sum bl32-hr.bin aen-evk-hr-dtb.bin xipImage.bin aen-rootfs.bin |
		tee "$OUT_DIR/SHA256SUMS")
}

gate
what="${1:-all}"
case "$what" in
tfa) build_tfa ;;
kernel) build_kernel ;;
rootfs) build_rootfs ;;
atoc) build_atoc ;;
all) build_tfa; build_kernel; build_rootfs; build_atoc ;;
*) die "usage: build.sh [tfa|kernel|rootfs|atoc|all]" ;;
esac
