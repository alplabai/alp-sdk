#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Cross build of the Cortex-A55 benchmark (#3205 rows 11 and 12): static
# aarch64 binaries that run on a Linux target with no extra files.
#
# Cross-platform scope: Linux-side helper.  It needs the aarch64-linux-gnu GCC;
# on macOS and Windows run it in the Linux container that README.md describes.
#
# Usage:   CMSIS_DSP=/path/to/CMSIS-DSP ./build.sh OUT_DIR
# Needs:   aarch64-linux-gnu-gcc and its objdump, a native gcc, cmake;
#          qemu-aarch64 optional (runs every binary once as a CORRECTNESS check -- times
#          measured under an emulator mean nothing).
# See README.md for the container command.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
sdk=$(cd "$here/../../.." && pwd)
dsp=${CMSIS_DSP:?set CMSIS_DSP to a CMSIS-DSP checkout}
out=${1:?usage: build.sh OUT_DIR}
CROSS=${CROSS:-aarch64-linux-gnu-}
JOBS=${JOBS:-4}
mkdir -p "$out/ref" "$out/bin"
out=$(cd "$out" && pwd)

# The SDK's portable parts, as src/yocto/CMakeLists.txt compiles them.
sdk_src=(src/dsp_dispatch.c src/backends/dsp/sw_fallback.c src/dsp_decimator.c
	src/pid.c src/ahrs.c src/backend.c src/common/alp_slot_claim.c
	src/yocto/dispatch_last_error_shim.c)
sdk_inc=(-I"$sdk/include" -I"$sdk/src" -I"$sdk/src/common" -I"$sdk/src/backends/audio")
warn=(-std=gnu11 -Wall -Wextra -Werror)

sdk_libs=()   # what the link needs after the SDK sources
sdk_build() { # compiler, output, flags...
	local cc=$1 bin=$2
	shift 2
	(cd "$sdk" && "$cc" "$@" -static "${sdk_inc[@]}" -I"$here" \
		"$here/a55_sdk.c" "${sdk_src[@]}" "${sdk_libs[@]}" -o "$bin" -lm -lpthread)
}

# ---- references, computed on the build host --------------------------------
gcc -O1 "${warn[@]}" "$here/a55_ref.c" -o "$out/ref/dsp_ref" -lm
"$out/ref/dsp_ref" >"$out/ref/dsp_ref.inc"
# The SDK parts with no textbook twin (decimator, PID, AHRS, CRC) are checked
# against the same sources built plain on the host.
sdk_build gcc "$out/ref/sdk_ref" -O0 -DA55_EMIT_REF=1 -DA55_BUILD='"ref"'
"$out/ref/sdk_ref" >"$out/ref/sdk_ref.inc"

table() { # a55_refs[] out of the arrays in the given files; first name wins
	printf '#include "a55_harness.h"\n'
	awk '/^static const double ref_/ { n = $4; sub(/\[\]$/, "", n); keep = !seen[n]++ }
	     keep' "$@"
	printf 'const a55_ref_t a55_refs[] = {\n'
	awk '/^static const double ref_/ { n = $4; sub(/\[\]$/, "", n); sub(/^ref_/, "", n)
	       if (!seen[n]++) printf "{ \"%s\", ref_%s, sizeof(ref_%s) / sizeof(double) },\n", n, n, n }' "$@"
	printf '{ 0, 0, 0 } };\n'
}
table "$out/ref/dsp_ref.inc" >"$out/ref/dsp_refs.c"
table "$out/ref/dsp_ref.inc" "$out/ref/sdk_ref.inc" >"$out/ref/sdk_refs.c"

# ---- row 12: CMSIS-DSP in three forms --------------------------------------
# The library is built by its own CMake (HOST=ON: no CMSIS-Core needed; NEON
# is its option that defines ARM_MATH_NEON).
#   novec     no ARM_MATH_NEON, GCC's two vectorisers off: really scalar
#   compiler  no ARM_MATH_NEON: GCC vectorises what it can on its own
#   neon      ARM_MATH_NEON: the kernels' hand-written Neon paths
# -O2 is the usual distribution default, -O3 -mcpu=cortex-a55 the tuned case.
novec="-fno-tree-vectorize -fno-tree-slp-vectorize"
for opt in O2 O3a55; do
	case $opt in
	O2) level="-O2" ;;
	O3a55) level="-O3 -mcpu=cortex-a55" ;;
	esac
	for form in novec compiler neon; do
		b="$out/cmsis-$form-$opt"
		flags=$level neon=OFF def=()
		[ "$form" = novec ] && flags="$level $novec"
		[ "$form" = neon ] && neon=ON def=(-DARM_MATH_NEON -I"$dsp/ComputeLibrary/Include"
			-flax-vector-conversions)
		cmake -S "$dsp/Source" -B "$b" -DCMAKE_SYSTEM_NAME=Linux \
			-DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_C_COMPILER="${CROSS}gcc" \
			-DCMAKE_AR="$(command -v "${CROSS}gcc-ar")" \
			-DCMAKE_CXX_COMPILER="${CROSS}gcc" -DCMAKE_CXX_COMPILER_WORKS=1 \
			-DCMAKE_C_FLAGS="$flags" -DCMAKE_BUILD_TYPE= -DHOST=ON -DNEON=$neon \
			-DCMSISDSP_INSTALL=OFF -DDISABLEFLOAT16=ON >"$b.cmake.log"
		cmake --build "$b" -j "$JOBS" >"$b.build.log"
		lib=$(find "$b" -name libCMSISDSP.a)
		# shellcheck disable=SC2086 # $flags is a list of options
		"${CROSS}gcc" $flags "${warn[@]}" -static -D__GNUC_PYTHON__ "${def[@]}" \
			-DA55_BUILD="\"$form-$opt\"" -I"$dsp/Include" -I"$here" \
			"$here/a55_dsp.c" "$out/ref/dsp_refs.c" "$lib" -o "$out/bin/a55-dsp-$form-$opt" -lm
	done
done

# ---- row 11: the SDK's portable C ------------------------------------------
declare -A sdk_flags=(
	[O2]="-O2"
	[O2a55]="-O2 -mcpu=cortex-a55"
	[O3]="-O3"
	[O3a55]="-O3 -mcpu=cortex-a55"
	[O3a55novec]="-O3 -mcpu=cortex-a55 $novec"
)
for name in O2 O2a55 O3 O3a55 O3a55novec; do
	# shellcheck disable=SC2086
	sdk_build "${CROSS}gcc" "$out/bin/a55-sdk-$name" ${sdk_flags[$name]} \
		"${warn[@]}" -DA55_BUILD="\"$name\"" "$out/ref/sdk_refs.c"
done

# ---- the SDK with CMSIS-DSP, as ALP_HAS_CMSIS_DSP=ON builds it -------------
# The libraries of row 12, without Neon ("plain") and with it ("neon").  As in
# cmake/alp-sdk-cmsis-dsp.cmake, the Neon form takes the FIR and the biquad
# built without ARM_MATH_NEON; linked before the library, they replace its own.
for opt in O2 O3a55; do
	case $opt in
	O2) level="-O2" ;;
	O3a55) level="-O3 -mcpu=cortex-a55" ;;
	esac
	for form in plain neon; do
		def=(-DALP_HAS_CMSIS_DSP=1 -D__GNUC_PYTHON__ -isystem "$dsp/Include")
		sdk_libs=()
		lib=compiler
		if [ "$form" = neon ]; then
			lib=neon
			def+=(-DARM_MATH_NEON -isystem "$dsp/ComputeLibrary/Include" -flax-vector-conversions)
			for k in arm_fir_f32 arm_biquad_cascade_df1_f32; do
				# shellcheck disable=SC2086 # $level is a list of options
				"${CROSS}gcc" $level -c -D__GNUC_PYTHON__ -DARM_MATH_LOOPUNROLL -DDISABLEFLOAT16 \
					-I"$dsp/Include" -I"$dsp/PrivateInclude" \
					"$dsp/Source/FilteringFunctions/$k.c" -o "$out/ref/$k-$opt.o"
				sdk_libs+=("$out/ref/$k-$opt.o")
			done
		fi
		sdk_libs+=("$(find "$out/cmsis-$lib-$opt" -name libCMSISDSP.a)")
		# shellcheck disable=SC2086
		sdk_build "${CROSS}gcc" "$out/bin/a55-sdkdsp-$form-$opt" $level "${def[@]}" \
			"${warn[@]}" -DA55_BUILD="\"$form-$opt\"" "$out/ref/sdk_refs.c"
	done
done
sdk_libs=()

# ---- who really uses vector arithmetic, read from the binaries -------------
# Counts, per function, the instructions that work on a vector arrangement
# (v0.4s and the like).  Loads, stores and constant moves do not count: they
# move data, they do not compute.  Only the code that is timed is listed: the
# CMSIS-DSP kernels, the SDK functions and the workloads' run_ wrappers.
vectors() { # binary -> "function count"
	"${CROSS}objdump" -d --no-show-raw-insn "$1" | awk '
		/^[0-9a-f]+ <.*>:$/ { f = substr($2, 2, length($2) - 3)
		                      if (f ~ /^(arm_|alp_|sw_|fft_|fir_|iir_|run_)/) n[f] += 0; else f = ""; next }
		f != "" && $2 !~ /^(ld|st|movi|mvni)/ && /v[0-9]+\.(8b|16b|4h|8h|2s|4s|1d|2d)([^0-9a-z]|$)/ { n[f]++ }
		END { for (f in n) print f, n[f] }' | sort
}
: >"$out/vector-report.txt"
for bin in "$out"/bin/a55-*; do
	vectors "$bin" | sed "s|^|$(basename "$bin") |" >>"$out/vector-report.txt"
done
if grep -E '^a55-[a-z]+-[A-Za-z0-9]*-?[A-Za-z0-9]*novec' "$out/vector-report.txt" | awk '$3 != 0' | grep .; then
	echo "ERROR: vector arithmetic in a build that must have none" >&2
	exit 1
fi

# ---- crypto against nocrypto: compare the code, do not time it -------------
# The two Yocto tunes differ only in "+crypto" on -mcpu.  The assembly is
# compared without the two lines that just name the CPU.  A source that does
# not compile stops the script: two empty files would compare as identical.
asm() { # output, cpu, flags and source...
	local to=$1 cpu=$2
	shift 2
	# An explicit exit: "set -e" does not apply inside "if same" or "same ||".
	(cd "$sdk" && "${CROSS}gcc" -mcpu="$cpu" "$@" -S -o "$to.tmp") || exit 1
	sed '/^[[:space:]]*\.\(arch\|cpu\)[[:space:]]/d' "$to.tmp" >"$to"
}
same() { # flags and source...
	asm "$out/ref/nocrypto.s" cortex-a55 "$@"
	asm "$out/ref/crypto.s" cortex-a55+crypto "$@"
	cmp -s "$out/ref/nocrypto.s" "$out/ref/crypto.s"
}
: >"$out/crypto-compare.txt"
for opt in O2 O3; do
	for src in "${sdk_src[@]}" tests/bench/a55/a55_sdk.c; do
		if same -$opt "${sdk_inc[@]}" -I"$here" -DA55_BUILD='"cmp"' "$src"; then r=identical; else r=DIFFERENT; fi
		echo "sdk -$opt $src $r" >>"$out/crypto-compare.txt"
	done
done
# The same question for every CMSIS-DSP source (not the f16 ones, which the
# builds above leave out), scalar and Neon.
for simd in compiler neon; do
	def=(-D__GNUC_PYTHON__ -DDISABLEFLOAT16)
	[ "$simd" = neon ] && def+=(-DARM_MATH_NEON -I"$dsp/ComputeLibrary/Include"
		-I"$dsp/Ne10" -flax-vector-conversions)
	total=0 diff=0
	for src in "$dsp"/Source/*/arm_*.c; do
		case $src in *_f16*) continue ;; esac
		total=$((total + 1))
		same -O3 "${def[@]}" -I"$dsp/Include" -I"$dsp/PrivateInclude" "$src" || diff=$((diff + 1))
	done
	echo "cmsis-dsp $simd -O3: $diff of $total sources differ" >>"$out/crypto-compare.txt"
done
rm -f "$out"/ref/*.s "$out"/ref/*.tmp
cat "$out/crypto-compare.txt"

"${CROSS}gcc" --version | head -1 >"$out/compiler.txt"
(cd "$out/bin" && sha256sum a55-* >SHA256SUMS)

if command -v qemu-aarch64 >/dev/null; then
	rc=0
	for b in "$out"/bin/a55-*; do
		qemu-aarch64 "$b" 0 >"$out/$(basename "$b").qemu.txt" || rc=1
		echo "$(basename "$b"): $(grep -c 'ok=1' "$out/$(basename "$b").qemu.txt") ok, $(grep -c 'ok=0' "$out/$(basename "$b").qemu.txt") bad"
	done
	exit $rc
fi
