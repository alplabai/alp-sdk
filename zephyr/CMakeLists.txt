# SPDX-License-Identifier: Apache-2.0
# Zephyr-module entry point for the Alp SDK.
#
# Loaded by Zephyr's build via zephyr/module.yml when CONFIG_ALP_SDK=y.
# Plain-CMake (add_subdirectory) consumers don't reach this file —
# they use the repo root CMakeLists.txt instead.

# Patch guard (#2766): fail configure when a feature this build enables needs a
# zephyr/patches.yml patch the workspace lacks (opt-out -DALP_SKIP_PATCH_CHECK=ON).
# Before the CONFIG_ALP_SDK early-return: the vendored CSI driver below builds
# without it.
include(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/cmake/alp_patch_guard.cmake)

# Clang on Cortex-M (alp-sdk#3200): use GCC's enum size (-fshort-enums).  No
# effect on a GCC build.  Before the CONFIG_ALP_SDK early return because the
# GCC-built prebuilts it matches are linked whether or not CONFIG_ALP_SDK is
# set; alp_clang.cmake has the details.
include(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/cmake/alp_clang.cmake)

# board.yaml `compiler:` guard (alp-sdk#3200): fail when an image's compiler is
# not the one requested (stale cache, inherited variant) or MCUboot ended up on
# Clang.  Before the CONFIG_ALP_SDK early return: MCUboot does not set it.
include(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/cmake/alp_compiler_guard.cmake)

# Post-link enum-size check (alp-sdk#3215): fail when a linked object's enums
# are not packed (a Clang object built without -fshort-enums), GCC or Clang
# image alike (opt-out -DALP_SKIP_ENUM_SIZE_CHECK=ON).  Before the
# CONFIG_ALP_SDK early return, like alp_clang.cmake.
include(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/cmake/alp_enum_size_guard.cmake)
# board.yaml `security.psa:` guard (alp-sdk#3217): fail when a requested
# CONFIG_BUILD_WITH_TFM / CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT did not survive
# Kconfig.  Before the CONFIG_ALP_SDK early return: alp.conf applies either way.
include(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/cmake/alp_psa_guard.cmake)

# Alif Ensemble build-bridge -- applied BEFORE the CONFIG_ALP_SDK early-return
# because it is needed for *any* Ensemble Zephyr build, not just alp-feature
# builds.  Upstream Zephyr v4.4's (minimal) Alif SoC layer omits
# soc/alif/ensemble/common/soc_common.h, but hal_alif v2.2.0 builds
# drivers/dma_event_router/src/dma_event_router.c *unconditionally* for the
# Ensemble family and that TU does `#include <soc_common.h>`.  Supply our
# bridge copy ONLY for Ensemble builds, so it cannot shadow another vendor's
# soc_common.h.  See zephyr/soc-bridge/alif/soc_common.h.
if(CONFIG_SOC_FAMILY_ENSEMBLE OR CONFIG_SOC_FAMILY_ENSEMBLE_RTSS)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif)
endif()

# Alif Ensemble on-die MRAM flash driver (compatible
# "alif,mram-flash-controller", base 0x80000000), vendored VERBATIM from the
# Apache-2.0 zephyr_alif fork.  Compiled into the DEFAULT Zephyr library via
# zephyr_sources_ifdef -- and DELIBERATELY BEFORE the CONFIG_ALP_SDK
# early-return below (the soc-bridge precedent) -- because the MCUboot
# bootloader image needs it but never sets CONFIG_ALP_SDK.  Upstream Zephyr
# v4.4 + hal_alif ship no flash-class driver for the MRAM (it is exposed only
# as a memory region), so MCUboot's flash_map has no driver to read/write
# slot0/slot1; this fork copy sets FLASH_HAS_DRIVER_ENABLED.  Pure CMSIS
# register/memory access: no private upstream header and no hal_alif library,
# so no extra include path.  Binding under zephyr/dts/bindings/flash_controller/;
# node in the board overlay.  ADR 0017 Tier-2 (INTERIM).
zephyr_sources_ifdef(CONFIG_MRAM_FLASH_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/flash/flash_mram_alif.c)

# Alif peripheral-flow PL330 DMA + its Event-Router mux.  Upstream Zephyr's
# dma_pl330 is MEMORY_TO_MEMORY only; this is the sdk-alif fork's peripheral-flow
# PL330 (MEMORY_TO/FROM_PERIPHERAL) + the evtrtr multiplexer, vendored with a
# DISTINCT compatible (alif,dma-pl330 / alif,dma-event-router) + config
# (DMA_PL330_ALIF) so it coexists with upstream's arm,dma-pl330 without symbol
# or devicetree collision.  Enables host-side DMA for continuous SPI streams
# (the CC3501E bridge).  Headers live under zephyr/include/ so the <zephyr/...>
# includes resolve.  ADR 0017 Tier-2 (fork-driver copy; upstream ships no
# peripheral-flow PL330) -- INTERIM, retires onto the opt-in sdk-alif fork.
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma)
if(DEFINED ZEPHYR_ALIF_MODULE_DIR)
  zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()
zephyr_sources_ifdef(CONFIG_DMA_PL330_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma/dma_pl330_alif.c)
zephyr_sources_ifdef(CONFIG_DMA_ALIF_EVENT_ROUTER
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma/dma_alif_event_router.c)
# Tier-1.5 glue: the PL330 boot-manager security latch the fork does in its
# soc_init (DMA0 on any core; the M55-HE-local DMA2 half self-gates on
# the enabled HE-local &dma2 node; the whole file self-gates on an alif,dma-pl330 node).
zephyr_sources_ifdef(CONFIG_DMA_PL330_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma/dma_alif_boot_latch.c)

# Tier-1.5 glue: AE822 (E8) DW GPIO functional-clock enable (CLKCTL_PER_SLV->
# GPIO_CTRL[n] bit 16) -- nothing in upstream gpio_dw or Zephyr's Alif SoC layer
# writes it, so an enabled port's APB registers respond but the pad never
# physically moves.  E7 has no such gate (SOC_FEAT_GPIO_HAS_CLOCK_ENABLE=0 in
# the DFP), hence the CONFIG_SOC_SERIES_E8 gate below rather than the whole
# Ensemble family.  Needed for any Ensemble-E8 build that uses a DW GPIO port,
# not just alp-feature builds, so this is applied before the CONFIG_ALP_SDK
# early-return (the soc-bridge / MRAM-flash precedent above).
# E4 (AE402FA0E5597) carries the same gate: AE402FA0E5597/include/soc_features.h:108
# SOC_FEAT_GPIO_HAS_CLOCK_ENABLE (1), and its DFP rtss_hp/soc.h:2477 has the same
# GPIO_CTRL[15] at CLKCTL_PER_SLV+0x80 (CLKCTL_PER_SLV_BASE 0x4902F000, :3639).
if(CONFIG_SOC_SERIES_E8 OR CONFIG_SOC_SERIES_E4)
    zephyr_sources_ifdef(CONFIG_GPIO_DW
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/gpio/gpio_clk_alif.c)
endif()

# Tier-1.5 glue: silence hal_alif's OSPI_XIP_SER (offset 0x10C) register
# touches on AE822 (E8) -- that register does not exist on this part
# (AE822FA0E5597/include/soc_features.h:89 SOC_FEAT_OSPI_HAS_XIP_SER (0);
# E7 has it (1) at AE722F80F55D5/soc_features.h:85, hence the
# CONFIG_SOC_SERIES_E8 gate below rather than the whole Ensemble family,
# mirroring the GPIO clock-enable gate above -- this repo's Zephyr port
# carries no E7 SoC layer today, so this cannot reach an E7 build even
# without the gate, but the gate is the correct scope regardless). hal_alif's
# ospi_xip_enable()/_disable() (modules/hal/alif drivers/ospi/src/ospi.c:810,
# :860) RMW that register unconditionally unless
# CONFIG_FLASH_ADDRESS_IN_SINGLE_FIFO_LOCATION is defined -- a symbol
# hal_alif never defines itself (it mirrors the vendor DFP's own
# SOC_FEAT_OSPI_ADDR_IN_SINGLE_FIFO_LOCATION, which is (1) on AE822 and (0)
# on E7 -- exactly complementary to SOC_FEAT_OSPI_HAS_XIP_SER on both parts).
# Without it, the RMW bus-faults (BFAR 0x8300010c; the register is genuinely
# absent from the AE822 SVD, not merely unmapped -- see
# flash_ospi_alif.c's file-header FOURTH section for the full citation
# chain). Applied for any Ensemble-E8 build that pulls in the hal_alif OSPI
# library (CONFIG_USE_ALIF_HAL_OSPI), not just alp-feature builds, so this is
# before the CONFIG_ALP_SDK early-return (the soc-bridge / MRAM-flash
# precedent above). Whether XiP then functions in single-FIFO-address mode
# on a populated AE822 is TBD -- out of scope; this only prevents the fault.
if(CONFIG_SOC_SERIES_E8)
    zephyr_compile_definitions(CONFIG_FLASH_ADDRESS_IN_SINGLE_FIFO_LOCATION)
endif()

# Custom fixed MPU region table for the AEN boards (mpu_regions_e8.c),
# REPLACING arm_mpu_regions.c's generic FLASH_0/SRAM_0 fallback -- restores
# the fork's MRAM exec/device split without the DT-node-append overlap bug
# (see the file header for the full root cause). Gated on the Ensemble SoC
# family AND CONFIG_CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS, which the AEN401 /
# AEN601 / AEN801 / AEN803 boards' hand-maintained `Kconfig` (not the generated
# Kconfig.alp_<board> / Kconfig.defconfig) sets: every one of them retargets
# the MRAM flash controller and carries the same boot/slot0/storage/atoc
# partition labels the table reads. The family guard is load-bearing: upstream
# selects CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS on many non-Alif SoCs (stm32h7,
# imxrt, nrf54h, rp2xxx, ...) whose trees have no MRAM labels and carry their
# own mpu_config, so the symbol alone must never pull this file in. Needed for
# ANY such Ensemble build -- including MCUboot itself, which never sets
# CONFIG_ALP_SDK -- so this is applied before the CONFIG_ALP_SDK early-return,
# mirroring the GPIO clock-enable / OSPI_XIP_SER precedents above.
if(CONFIG_SOC_FAMILY_ENSEMBLE OR CONFIG_SOC_FAMILY_ENSEMBLE_RTSS)
    zephyr_sources_ifdef(CONFIG_CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/mpu_regions_e8.c)
endif()

# Flex-IO bank 1.8 V mode (VBAT GPIO_CTRL bit 0), set only by boards whose
# VDD_IO_FLEX is a 1.8 V rail.  A pad-level board fact, so applied before the
# CONFIG_ALP_SDK early-return like the MPU table above.
zephyr_sources_ifdef(CONFIG_ALIF_FLEX_IO_1V8
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/flex_io_1v8_e8.c)

# Ensemble I2C controller handover between the M55 cores (alp,i2c-handover DT
# node): pure SoC glue, needed by a build that has the node whether or not it
# sets CONFIG_ALP_SDK, so applied before the early-return.
zephyr_sources_ifdef(CONFIG_ALIF_I2C_HANDOVER
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/i2c_handover.c)

if(NOT CONFIG_ALP_SDK)
    return()
endif()

zephyr_library_named(alp_sdk)

zephyr_library_sources(
    # Runtime capability table -- always compiled; pure .rodata, no Kconfig guard.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/cap.c
    # alp_status_name() / alp_status_description() -- generated from the
    # alp_status_t enum (scripts/gen_status_strings.py).  The name table is
    # always compiled (pure .rodata); the description table gates on
    # CONFIG_ALP_STATUS_DESCRIPTIONS internally so this TU compiles either way.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/status_strings.c
    # SDK lifecycle (alp_init / alp_deinit) -- OS-agnostic, always compiled.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/init.c
    # Runtime SDK-version accessor -- always compiled; pure .rodata.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/version.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/delay_zephyr.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/handles.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/last_error.c
    # Camera class dispatcher + stub backend.  The real Zephyr
    # drivers/video/ backend (priority 50) + V2N N44 ISP-aware
    # backend (priority 100 on renesas:rzv2n:n44) ride above the
    # wildcard stub via the opt-in Kconfigs below.  Vendor-ext
    # bodies for the Mali-C55 (NOSUPPORT today) + V2N N44 ISP
    # (ALP_OK skeleton) compile unconditionally so apps that
    # #include the ext headers link cleanly regardless of which
    # silicon they target.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/camera_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/camera/zephyr_stub.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/alif/camera.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/renesas/camera.c
    # JPEG-encoder class dispatcher + stub backend.  Task 1 of the
    # encoder rollout: the JPEG class must exist on every board,
    # defaulting to the NOT_IMPLEMENTED stub.  The software baseline
    # (CONFIG_ALP_SDK_JPEG_SW_BASELINE, Task 2) and Alif Hantro VC9000E
    # (CONFIG_ALP_SDK_JPEG_ALIF_HANTRO, Task 3/4) backends outrank it
    # below once enabled.
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/jpeg_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/jpeg/zephyr_stub.c
)

# Word-copy memcpy() override for -Os Ensemble images (issue #2285).  The
# core loop (src/common/alp_fast_memcpy_core.c) is OS-agnostic and also
# linked directly into the host unit test (tests/unit/fast_memcpy); this
# TU is just the memcpy()/__aeabi_memcpy*() aliases onto it, so it is
# gated separately and only compiled into real Zephyr/picolibc images.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_FAST_MEMCPY
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/alp_fast_memcpy_core.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/fast_memcpy.c
)

# Doubleword memset() override for -O2 Cortex-M55 images with the FPU on,
# hard-float or softfp ABI (issue #3205).
if(CONFIG_ALP_SDK_FAST_MEMSET)
    set(_alp_fast_memset_source ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/fast_memset.c)
    zephyr_library_sources(${_alp_fast_memset_source})
    # memset() runs before the FPU/MVE, the stack canary and thread-local
    # storage are set up, so it may use none of them, and it must never store
    # to an unaligned address.  No LTO: the compiler creates memset() calls
    # after LTO has already decided which symbols to keep.
    # tests/scripts/test_fast_memset_build_guard.py compiles with the same
    # flags; change them together.
    if(COMPILER STREQUAL "clang")
        set(_alp_fast_memset_no_fp -mno-implicit-float)
    else()
        set(_alp_fast_memset_no_fp -mgeneral-regs-only)
    endif()
    set_property(SOURCE ${_alp_fast_memset_source} APPEND PROPERTY COMPILE_OPTIONS
        ${_alp_fast_memset_no_fp}
        -mno-unaligned-access
        -fomit-frame-pointer
        -fno-stack-protector
        -fno-lto
    )
endif()

# JPEG software baseline fallback (Task 2): portable TooJpeg-derived
# encoder, silicon_ref="*" priority 50 -- outranks the NOT_IMPLEMENTED
# stub above on every board.  Default y (see zephyr/kconfigs/jpeg.kconfig)
# so <alp/jpeg.h> encodes for real out of the box; opt out only to shave
# the ROM if a board is guaranteed to always resolve the Task 3/4 Hantro
# hardware backend instead.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_JPEG_SW_BASELINE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/jpeg/sw_baseline.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/jpeg/vendor/toojpeg_baseline.c
)

# Alif Ensemble E8 Hantro VC9000E hardware JPEG-encoder backend (Task 3/4):
# silicon_ref="alif:ensemble:e8" priority 100 -- outranks both the stub and
# the software baseline on AEN silicon once the jpeg0 DT node is enabled.
# Drives the vendored+v4.4-ported zephyr/drivers/video/jpeg_hantro_vc9000e.c
# (CONFIG_VIDEO_JPEG_HANTRO_VC9000E, wired further down this file).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_JPEG_ALIF_HANTRO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/jpeg/alif_hantro.c
)

# Boot-identity banner (CONFIG_ALP_SDK_BANNER, default y) -- one line at
# APPLICATION init naming the SDK + SoM + manufacturer.  Data-driven from the
# SoM identity EEPROM when CONFIG_ALP_SDK_HW_INFO is on (src/zephyr/alp_banner.c).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_BANNER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/alp_banner.c)

# E1M EVK HX8394 panel bring-up with retries (src/zephyr/panel_init_retry.c):
# compiles to nothing unless a deferred-init `lcd_panel` HX8394 node exists.
zephyr_library_sources_ifdef(CONFIG_DISPLAY
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/panel_init_retry.c)

# Display backlight default brightness (alp,display-backlight DT node ->
# led_set_brightness() at APPLICATION init): compiles to nothing without a node.
zephyr_library_sources_ifdef(CONFIG_LED
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/display_backlight.c)

# Alp SoM console (CONFIG_ALP_SDK_CONSOLE) -- the `alp` Zephyr-shell command
# tree.  Each group is its own TU attaching to the `alp` root via the
# decentralized SHELL_SUBCMD_ADD section mechanism, so they list here flat.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CONSOLE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_mem.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_gpio.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_i2c.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_periph.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_sys.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CONSOLE_CMD_COMPANION
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_wifi.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_ble.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_diag.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_ota.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_sock.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_spi.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/console/alp_console_companion_gpio.c)




# Storage class dispatcher + backends.
# The dispatcher compiles unconditionally so apps that depend on the
# <alp/storage.h> ABI always link cleanly; each backend gates on its
# own Kconfig so builds that don't enable a path don't pay its code
# size.  The vendor-ext body src/backends/ext/alif/storage.c compiles
# unconditionally -- the Alif SecAES key-provision body (issue #224)
# internally #ifdefs its one vendor include (<se_service.h>) behind
# CONFIG_ALP_SDK_STORAGE_ALIF_SECAES, so the file still links on every
# board regardless of which vendor Kconfig is on.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/storage_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/alif/storage.c)

if(CONFIG_ALP_SDK_STORAGE_ZEPHYR_FLASH)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/storage/zephyr_flash.c)
endif()

if(CONFIG_ALP_SDK_STORAGE_ZEPHYR_DISK)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/storage/zephyr_disk.c)
endif()

if(CONFIG_ALP_SDK_STORAGE_ZEPHYR_LITTLEFS)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/storage/zephyr_littlefs.c)
    # zephyr_littlefs.c includes <zephyr/fs/littlefs.h>, which itself
    # includes <lfs.h> from the upstream littlefs module -- but that
    # header lives outside ZEPHYR_BASE, so the compiler can't find it
    # without this module's include dir on the path. Zephyr's own
    # subsys/fs/littlefs_fs.c gets this for free via the `LITTLEFS`
    # INTERFACE target (zephyr/modules/littlefs/CMakeLists.txt); our
    # alp-sdk zephyr module is a separate CMake library, so it needs
    # its own copy of the include path. ZEPHYR_LITTLEFS_MODULE_DIR is
    # set by Zephyr's module-resolution pass whenever modules/fs/littlefs
    # is present (default-enabled `fs` group in Zephyr's own west.yml,
    # so both an alp-sdk-topdir workspace and CI's `west init -m zephyr`
    # workspace pick it up) -- guard on it being defined rather than
    # assuming presence.
    if(DEFINED ZEPHYR_LITTLEFS_MODULE_DIR)
        zephyr_library_include_directories(${ZEPHYR_LITTLEFS_MODULE_DIR})
    endif()
endif()

# Renesas RZ SCI-B Simple-SPI controller driver + vendored FSP module.
# The on-module GD32 supervisor SPI fast path is wired to SCI7 (P76/P77/P96/P97
# = MOSI7/MISO7/SCK7/SS7), an SCI channel in clock-synchronous Simple-SPI mode,
# NOT the dedicated SPI_B IP.  Unlike SPI_B, the rzv FSP ships no SCI-SPI module,
# so the FSP r_sci_b_spi.c (BSD-3, near-identical to the RA source -- one
# documented one-line deviation -- with an RZ cfg shim) is carried here under
# zephyr/drivers/spi/r_sci_b_spi/ and gated by
# USE_RZ_FSP_SCI_B_SPI.  Both the glue driver and the FSP module need Zephyr's
# private drivers/spi/spi_context.h on the include path.
if(CONFIG_SPI_RENESAS_RZ_SCI_B)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/spi/spi_renesas_rz_sci_b.c)
    zephyr_library_include_directories(${ZEPHYR_BASE}/drivers/spi)
endif()
if(CONFIG_USE_RZ_FSP_SCI_B_SPI)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/spi/r_sci_b_spi/r_sci_b_spi.c)
    zephyr_library_include_directories(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/spi/r_sci_b_spi)
    # hal_renesas's R_BSP_MODULE_START/STOP wrap a `{ ... }` block macro in
    # parentheses, a GNU statement expression split across two macro
    # expansions.  Clang rejects that under -Werror
    # (-Wcompound-token-split-by-macro); GCC has no such warning.  The macros
    # are vendor headers and expand to the same code either way, so silence
    # the warning for the two FSP files built here, r_sci_b_spi.c and
    # r_dmac_b.c below, only (alp-sdk#3200).
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set_source_files_properties(
            ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/spi/r_sci_b_spi/r_sci_b_spi.c
            ${ZEPHYR_HAL_RENESAS_MODULE_DIR}/drivers/rz/fsp/src/rzv/r_dmac_b/r_dmac_b.c
            PROPERTIES COMPILE_OPTIONS -Wno-compound-token-split-by-macro)
    endif()
    # SCI7 DMA fast path: the rzv FSP DMAC-B transfer driver.  hal_renesas
    # ships it for rzv2n (src/rzv/r_dmac_b + the SCI7 RXI/TXI trigger events in
    # bsp/mcu/rzv2n/bsp_dmac.h) and does compile it under
    # CONFIG_USE_RZ_FSP_DMAC_B, but that option is not selected here and the
    # rzv2n devicetree has no dmac node, so the glue driver hand-instantiates
    # the transfer_instance_t pair and we build the FSP module ourselves.  Its
    # r_dmac_b_cfg.h shim lives in the r_sci_b_spi include dir above.  The DMA
    # path stays gated off until the Renesas ER on SCI7+DMAC-B is answered.
    zephyr_library_sources(
        ${ZEPHYR_HAL_RENESAS_MODULE_DIR}/drivers/rz/fsp/src/rzv/r_dmac_b/r_dmac_b.c)
    zephyr_library_include_directories(
        ${ZEPHYR_HAL_RENESAS_MODULE_DIR}/drivers/rz/fsp/inc/instances/rzv)
endif()

# Renesas RZ/V2N MHU-B inter-core mailbox -- vendor+adapted FSP module (alp-sdk
# #683).  RZ/V2N's MHU is the "MHU-B" IP (a non-linear 42-slot register
# crossbar, hal_renesas's bsp_mhu_b.h), NOT the plain linear MHU the upstream
# Zephyr mbox_renesas_rz_mhu.c + FSP r_mhu_ns.c pair implements -- that pair
# does not compile for rzv2n (BSP_FEATURE_MHU_NS_VALID_CHANNEL_MASK /
# _SEND_TYPE_RSP_VALID_CHANNEL_MASK are undefined for this SoC).  Renesas ships
# no r_mhu_b_ns FSP module for any part, so it is carried here as a from-scratch
# adaptation (structurally mirroring r_mhu_ns.c/.h) under
# zephyr/drivers/mbox/r_mhu_b_ns/, gated by USE_RZ_FSP_MHU_B; the Zephyr glue
# (distinct compatible `renesas,rz-mhu-b-mbox`, NOT a patch of
# mbox_renesas_rz_mhu.c) is zephyr/drivers/mbox/mbox_renesas_rz_mhu_b.c, gated
# by MBOX_RENESAS_RZ_MHU_B.  vendor-ext.  #697 (E1M-X V2N-M1 silicon):
# init/attach and the A55->M33 receive path are silicon-proven; mbox_send()
# (M33->A55) is unexercised and does not reach the A55 on this topology -- see
# mbox_renesas_rz_mhu_b.c's header for the full status and r_mhu_b_ns.c's file
# header for the register-semantic notes.
zephyr_library_sources_ifdef(CONFIG_MBOX_RENESAS_RZ_MHU_B
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mbox/mbox_renesas_rz_mhu_b.c)
if(CONFIG_USE_RZ_FSP_MHU_B)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mbox/r_mhu_b_ns/r_mhu_b_ns.c)
    zephyr_library_include_directories(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mbox/r_mhu_b_ns)
    # R_BSP_MODULE_START: same Clang-only warning as r_sci_b_spi.c above.
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set_source_files_properties(
            ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mbox/r_mhu_b_ns/r_mhu_b_ns.c
            PROPERTIES COMPILE_OPTIONS -Wno-compound-token-split-by-macro)
    endif()
endif()

# ipc_service backend for the V2N/V2M CM33 <-> A55 rpmsg link, so <alp/rpc.h>
# (src/backends/rpc/zephyr_drv.c) runs on the CM33; the resource table + beacon
# are shared with examples/multicore/rpmsg-v2n/m33_sm.  Config:
# IPC_SERVICE_BACKEND_ALP_V2N_RPMSG (zephyr/kconfigs/ipc-v2n-rpmsg.kconfig).
if(CONFIG_IPC_SERVICE_BACKEND_ALP_V2N_RPMSG)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipc/ipc_alp_v2n_rpmsg.c
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipc/alp_v2n_beacon.c
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipc/resource_table.c)
    zephyr_library_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipc)
endif()

# Renesas RZ/V2N CM33 watchdog (WDT0) -- vendored+adapted FSP r_wdt module.
# hal_renesas ships r_wdt for rza/rzn/rzt only and upstream Zephyr's
# wdt_renesas_rz.c cannot bind RZ/V2N (see wdt_renesas_rzv.c's header), so the rzt
# r_wdt.c is carried here, adapted for the CM33's WDT0, under
# zephyr/drivers/watchdog/r_wdt/ (gated by USE_RZ_FSP_WDT_RZV) with the Zephyr glue
# zephyr/drivers/watchdog/wdt_renesas_rzv.c (compatible `renesas,rzv-wdt`, gated
# by WDT_RENESAS_RZV).  BENCH-UNVERIFIED.
zephyr_library_sources_ifdef(CONFIG_WDT_RENESAS_RZV
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/watchdog/wdt_renesas_rzv.c)
if(CONFIG_USE_RZ_FSP_WDT_RZV)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/watchdog/r_wdt/r_wdt.c)
    zephyr_library_include_directories(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/watchdog/r_wdt)
    # R_BSP_MODULE_START: same Clang-only warning as r_sci_b_spi.c above.
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set_source_files_properties(
            ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/watchdog/r_wdt/r_wdt.c
            PROPERTIES COMPILE_OPTIONS -Wno-compound-token-split-by-macro)
    endif()
endif()

# Alif Ensemble ARM MHUv2 inter-core mailbox driver -- vendor-ext,
# BENCH-UNVERIFIED.  Carried here (not upstream Zephyr) so it survives a
# `west update`.  Standard Zephyr MBOX-class driver (DT_DRV_COMPAT
# alif_mhuv2_mbox); doorbell-only, backs alp_rpc_open / OpenAMP static-vrings on
# AEN.  Cannot build under native_sim (Cortex-M55 target), hence
# bench-unverified in CI.  Driver: zephyr/drivers/mbox/mbox_alif_mhuv2.c;
# binding: zephyr/dts/bindings/mbox/alif,mhuv2-mbox.yaml.
zephyr_library_sources_ifdef(CONFIG_MBOX_ALIF_MHUV2
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mbox/mbox_alif_mhuv2.c)

# Alif Ensemble Secure-Enclave TRNG entropy driver (#2192) -- Tier 1.5 glue over
# hal_alif's se_service_get_rnd_num(). Binding:
# zephyr/dts/bindings/entropy/alif,se-trng.yaml.
zephyr_library_sources_ifdef(CONFIG_ENTROPY_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/entropy/entropy_alif_se.c)

# Alif Ensemble whole-chip restart request to the Secure Enclave, usable in an
# NMI (#3273) -- Tier 1.5 glue over hal_alif's protocol headers + ipm_arm_mhuv2.c.
# The watchdog and sys_reboot() use it, each with its own option.
if(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET OR CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/se_soc_reset.c)
endif()
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/se_sys_reboot.c)
# The reason of the last restart, for Zephyr's hwinfo API; writes and reads the mark.
zephyr_library_sources_ifdef(CONFIG_HWINFO_ALIF_ENSEMBLE
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c)
if((CONFIG_SOC_FAMILY_ENSEMBLE OR CONFIG_SOC_FAMILY_ENSEMBLE_RTSS)
   AND CONFIG_REBOOT AND NOT CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT)
    message(WARNING "sys_reboot() hangs the core in this build, because "
        "CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT is off. It needs the Secure Enclave "
        "services (CONFIG_HAS_ALIF_SE_SERVICES) and the main RAM in DTCM (chosen "
        "zephyr,sram). Ignore this if the program never calls sys_reboot() or has "
        "its own sys_arch_reboot(). CONFIG_RUNTIME_NMI, which the watchdog needs, "
        "also switches CONFIG_REBOOT on. See alp-sdk#3273.")
endif()

# GD32G553 supervisor TRNG entropy driver (#2951), chosen as zephyr,entropy on
# the V2N/V2M CM33 boards. Binding: zephyr/dts/bindings/entropy/alp,gd32-trng.yaml.
zephyr_library_sources_ifdef(CONFIG_ENTROPY_ALP_GD32_TRNG
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/entropy/entropy_alp_gd32_trng.c)

# Alif Ensemble hardware-semaphore (HWSEM) driver -- vendor-ext, BENCH-UNVERIFIED.
# AMP request/release latch shared between the two RTSS cores (M55-HE <-> M55-HP).
# HWSEM has no upstream Zephyr device class, so this is a "misc" (no-class) driver
# exposing a tiny take/give API (DT_DRV_COMPAT alif_hwsem).  Cannot build under
# native_sim (Cortex-M55 target), hence bench-unverified in CI.  Driver:
# zephyr/drivers/misc/alif_hwsem/hwsem_alif.c; binding:
# zephyr/dts/bindings/misc/alif,hwsem.yaml.  Its own include dir is exposed so an
# app (the regcheck example) can include "hwsem_alif.h" for the take/give API.
zephyr_library_sources_ifdef(CONFIG_HWSEM_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/misc/alif_hwsem/hwsem_alif.c)
if(CONFIG_HWSEM_ALIF)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/misc/alif_hwsem)
endif()

# (Retired per ADR 0017) No Alif LPI2C driver: LPI2C0 is slave-only
# (TRM §3.17.4), so a master driver is a dead end; the housekeeping trio is
# Tier-3 (Alif SE services), edge I2C is Tier-1 upstream i2c_dw.

# Alif Ensemble Ethernet (GMAC) platform glue backing upstream's DWC Ethernet
# QoS core (compatible alif,ethernet); driver: zephyr/drivers/ethernet/eth_dwmac_alif_ensemble.c,
# binding: zephyr/dts/bindings/ethernet/alif,ethernet.yaml.  The clock id it
# enables (ALIF_ETHERNET_CLK) is re-encoded for the upstream alif,clockctrl in
# zephyr/include/zephyr/dt-bindings/clock/alif-ensemble-clocks-ext.h.
# BENCH-VERIFIED E8 2026-06-17 (real DHCP lease, server-side REACHABLE).
zephyr_library_sources_ifdef(CONFIG_ETH_DWMAC_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ethernet/eth_dwmac_alif_ensemble.c)
# The glue uses the core's private header (struct dwmac_priv); upstream keeps it
# in drivers/ethernet/dwc_mac/, so expose that dir on the include path.
if(CONFIG_ETH_DWMAC_ALIF)
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/ethernet/dwc_mac)
endif()

# Silicon-verified on E1M-AEN803 (bench run 202: DHCP lease + ping, rings/pools
# in SRAM0, main RAM on DTCM, aen-ethernet-link). E1M-AEN801 is build-verified
# only (same E8 memory map, not itself benched); aen-evk-demo's use of this
# same mechanism -- sharing its 64 KiB SRAM0 window between the relocated
# rings/pools and separate JPEG buffers -- is build-verified only, not
# benched. The GMAC DMA cannot reach the M55 DTCM, so
# subsys/net/ip/net_pkt.c's net_buf pools (__noinit) must land in the same
# SRAM region as the descriptor rings the driver places via the ethernet
# node's `memory-region` (zephyr/drivers/ethernet/eth_dwmac_alif_ensemble.c) --
# rather than moving ALL of main RAM there with `chosen { zephyr,sram =
# &sram0; }`, which is slower and intermittently breaks the ISP.  Resolve the
# region name from DT at configure time, the same way the driver resolves the
# node (DT_INST_PHANDLE(0, memory_region) on the sole `alif,ethernet`
# instance): the ethernet node's memory-region phandle (exported as that
# node's path, single phandle props per gen_dts_cmake.py), then that node's
# zephyr,memory-region string (e.g. "SRAM0").  LIMIT: only net_pkt.c's own
# pools are relocated -- an application's own net_buf pool (e.g.
# NET_PKT_DATA_POOL_DEFINE via net_context_setup_pools) still lands on DTCM
# and the DMA would silently fail against it.  With
# CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION unset this whole block is
# skipped (net_pkt.c keeps its default placement); with it set but no usable
# memory-region resolving, this prints a CMake WARNING -- not a silent no-op.
if(CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION)
    dt_comp_path(alif_eth_node_path COMPATIBLE "alif,ethernet" INDEX 0)
    if(alif_eth_node_path)
        dt_prop(alif_eth_dma_region_path PATH "${alif_eth_node_path}" PROPERTY "memory-region")
    endif()

    # HAZARD GUARD. The SoC dtsi now sets `memory-region = <&sram0>;`
    # unconditionally on this node. If a board/app overlay ALSO points
    # `chosen { zephyr,sram = ...; }` at that SAME node (e.g. the old
    # whole-RAM-move `&sram0`), the linker allocates BOTH the whole
    # system-RAM region AND the separately-named memory-region linker
    # region into the identical address window, independently, with NO
    # link-time warning -- main RAM's .data/.bss/.noinit/stacks silently
    # alias on top of the DMA-relocated net_buf pools and the descriptor
    # rings. This is the exact class of corruption
    # examples/aen/aen-evk-demo's overlay documents and works around by
    # giving the two consumers disjoint windows; catch the unguarded case
    # at configure time instead of at a garbled bench run.
    if(alif_eth_dma_region_path)
        dt_chosen(alif_chosen_sram_path PROPERTY "zephyr,sram")
        if(DEFINED alif_chosen_sram_path AND alif_chosen_sram_path STREQUAL alif_eth_dma_region_path)
            message(FATAL_ERROR
                "CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION is set and the ethernet "
                "node's memory-region resolves to the SAME node as chosen "
                "zephyr,sram (${alif_chosen_sram_path}). The linker would place main "
                "RAM (.data/.bss/.noinit, stacks) and the DMA-region-relocated "
                "net_buf pools/descriptor rings in the SAME address window with NO "
                "warning. Fix ONE of: (1) drop the `chosen { zephyr,sram = ...; }` "
                "override so main RAM stays on its generated default (DTCM), or "
                "(2) `/delete-property/ memory-region;` on the ethernet node AND set "
                "CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION=n to fall back to the "
                "whole-RAM-move mechanism cleanly.")
        endif()
    endif()

    if(alif_eth_dma_region_path)
        dt_prop(alif_eth_dma_region_name PATH "${alif_eth_dma_region_path}"
            PROPERTY "zephyr,memory-region")
    endif()
    if(alif_eth_dma_region_name)
        foreach(alif_eth_dma_region_loc DATA BSS NOINIT)
            zephyr_code_relocate(FILES ${ZEPHYR_BASE}/subsys/net/ip/net_pkt.c
                LOCATION ${alif_eth_dma_region_name}_${alif_eth_dma_region_loc})
        endforeach()
    else()
        message(WARNING "CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION is set but the "
            "ethernet node has no usable memory-region -- net_pkt.c's net_buf pools "
            "stay on DTCM, unreachable by the GMAC DMA.")
    endif()
endif()

# HAZARD GUARD (#2858), same class as the ethernet one above: the SDHC bounce
# buffer and ADMA descriptor table default to the "SRAM0" memory-region on
# Ensemble. An app that ALSO moves main RAM there with `chosen { zephyr,sram =
# &sram0; }` (the pre-#2858 SD workaround) gets .data/.bss and the DMA
# buffers linked into the same window with no warning, and every descriptor
# write lands on live data. Refuse at configure time.
if(CONFIG_SDHC_DWC_BOUNCE_BUFFER OR CONFIG_SDHC_DESCRIPTOR_USE_SECTION)
    dt_chosen(alif_sdhc_chosen_sram PROPERTY "zephyr,sram")
    dt_nodelabel(alif_sdhc_sram0 NODELABEL "sram0")
    if(DEFINED alif_sdhc_chosen_sram AND alif_sdhc_sram0
       AND alif_sdhc_chosen_sram STREQUAL alif_sdhc_sram0
       AND (CONFIG_SDHC_DWC_BOUNCE_BUFFER_SECTION STREQUAL "SRAM0"
            OR CONFIG_SDHC_DESCRIPTOR_SECTION STREQUAL "SRAM0"))
        message(FATAL_ERROR
            "chosen zephyr,sram is sram0 and the SDHC bounce buffer / ADMA "
            "descriptor table are placed in the SRAM0 memory-region: the linker "
            "would put main RAM and the SD DMA buffers in the SAME window. Drop "
            "the `zephyr,sram = &sram0` override -- since #2858 the driver "
            "bounces DTCM buffers itself, so main RAM can stay in DTCM.")
    endif()
endif()

# Alif Ensemble DWC_ssi SPI (compatible alif,dwc-ssi-spi), vendored from the
# Apache-2.0 zephyr_alif fork; distinct compatible so it doesn't collide with
# upstream spi_dw.  The driver reuses upstream's private spi_context.h, so put
# drivers/spi on the include path (the SCI-B/eth precedent).
zephyr_library_sources_ifdef(CONFIG_SPI_DW_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/spi/spi_dw_alif.c)
if(CONFIG_SPI_DW_ALIF)
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/spi)
endif()

# Alif Ensemble OSPI/HexSPI (compatible "snps,designware-ospi"), an in-tree
# thin driver over the Apache-2.0 hal_alif drivers/ospi register library
# (CONFIG_USE_ALIF_HAL_OSPI, see the OSPI_ALIF Kconfig for the
# add_subdirectory_ifdef precedent shared with USE_ALIF_HAL_UTIMER/_ANALOG).
# hal_alif's own ospi CMakeLists is header-self-contained (its
# zephyr_include_directories(include) fires when USE_ALIF_HAL_OSPI pulls the
# subdirectory in), so no extra include path is needed here.  See the
# OSPI_ALIF Kconfig help + flash_ospi_alif.c's own header for the current
# read/write/erase coverage (#915: read, read_jedec_id, sfdp_read, write and
# erase are implemented and bench-verified); examples/aen/aen-ospi-regcheck
# proves the controller-register path by default and its opt-in #915
# self-test erases, programs and restores one sector through flash_driver_api.
zephyr_library_sources_ifdef(CONFIG_OSPI_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/flash/flash_ospi_alif.c)

# Arm MHUv2 mailbox IPM driver (compatible "alif,mhuv2-ipm"), vendored from the
# Apache-2.0 zephyr_alif fork (drivers/ipm/ipm_arm_mhuv2.c + ipm_arm_mhuv2.h).
# Upstream Zephyr v4.4 ships only the MHUv1 ipm_mhu.c.  This is the v2 mailbox
# the Ensemble Secure-Enclave service channel rides on: the Apache-2.0 hal_alif
# SE client (se_services/zephyr/src/se_service.c, built by hal_alif itself under
# CONFIG_HAS_ALIF_SE_SERVICES) drives it through Zephyr's IPM API.  Self-contained
# (its register header sits beside it), so put drivers/ipm on the include path
# for the driver's own "ipm_arm_mhuv2.h".  Nodes in the E8 SoC overlay
# (seservice0r/seservice0s + the se_service root node).  ADR 0017 Tier-2.
zephyr_library_sources_ifdef(CONFIG_ARM_MHUV2
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipm/ipm_arm_mhuv2.c)
if(CONFIG_ARM_MHUV2)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/ipm)
endif()

# hal_alif's SE client (se_service.c, built by the hal_alif module itself under
# CONFIG_HAS_ALIF_SE_SERVICES) does `#include <soc_memory_map.h>` for
# local_to_global() (the SE message buffer's CPU->global address translation).
# hal_alif only puts its common/include dir on the path under CONFIG_RTSS_HE/HP
# (common/CMakeLists.txt) -- which holds here, but add it explicitly so the SE
# client resolves the header on any Ensemble RTSS build (the video-driver
# precedent above).
if(CONFIG_HAS_ALIF_SE_SERVICES)
    zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()

# Alif Ensemble UTIMER PWM + counter class drivers (compatibles alif,pwm /
# alif,utimer-counter), over the hal_alif drivers/utimer register library
# (the drivers select USE_ALIF_HAL_UTIMER).  Bindings under
# zephyr/dts/bindings/{pwm,counter,timer}/; nodes in the E8 SoC overlay.
zephyr_library_sources_ifdef(CONFIG_PWM_ALIF_UTIMER
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/pwm/pwm_alif_utimer.c)
zephyr_library_sources_ifdef(CONFIG_COUNTER_ALIF_UTIMER
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/counter/counter_alif_utimer.c)

# Synopsys DesignWare APB RTC counter (compatible "snps,dw-apb-rtc"), the E8
# always-on LPRTC at lprtc@42000000.  A free-running 32-bit up-counter with one
# compare/alarm channel -- a DIFFERENT IP from upstream's counter_dw_timer.c
# (snps,dw-timers = DW APB Timers).  Driver + register header vendored Tier-2
# from the Apache-2.0 zephyr_alif fork; binding under
# zephyr/dts/bindings/counter/; node in the E8 SoC overlay.
zephyr_library_sources_ifdef(CONFIG_COUNTER_RTC_SNPS_DW
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/counter/counter_dw_rtc.c)

# Alif Ensemble LPTIMER counter (compatible "alif,lptimer"), the always-on
# lptimer@42001000 block: four independent 32-bit DOWN-counters clocked from the
# VBAT-domain LF source.  A DISTINCT always-on IP from the LPRTC (snps,dw-apb-rtc
# above) and the UTIMER counter.  Clean-room Tier-1.5 driver written directly
# over the memory-mapped registers (the zephyr_alif fork ships no LPTIMER driver
# or "alif,lptimer" binding); binding under zephyr/dts/bindings/counter/; node in
# the E8 SoC overlay.
zephyr_library_sources_ifdef(CONFIG_COUNTER_ALIF_LPTIMER
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/counter/counter_alif_lptimer.c)

# Alif Ensemble ADC class driver (compatible "alif,adc"), vendored VERBATIM from
# the Apache-2.0 zephyr_alif fork; hal_alif ships no ADC class driver, only the
# analog_ctrl VREF helper library (drivers/analog), so the driver selects
# USE_ALIF_HAL_ANALOG to pull that in.  The driver reuses upstream's private
# adc_context.h, so put drivers/adc on the include path (the spi_context.h
# precedent above).  Bindings under zephyr/dts/bindings/adc/; nodes in the E8
# SoC overlay.  ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_ADC_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/adc/adc_alif.c)
if(CONFIG_ADC_ALIF)
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/adc)
endif()

# Alif Ensemble DAC12 class driver (compatible "alif,dac"), vendored VERBATIM
# from the Apache-2.0 zephyr_alif fork; hal_alif ships no DAC class driver, only
# the analog_ctrl VREF helper library (drivers/analog), so the driver selects
# USE_ALIF_HAL_ANALOG to pull that in (shared with ADC_ALIF).  Unlike the ADC, the
# DAC driver pulls in no private upstream context header, so no extra include dir
# is needed.  Bindings under zephyr/dts/bindings/dac/; nodes in the E8 SoC
# overlay.  ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_DAC_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dac/dac_alif.c)

# Alif Ensemble CRC engine driver (compatible "alif,crc"), a CLEAN-ROOM in-tree
# driver implementing the UPSTREAM Zephyr v4.4 CRC class API
# (<zephyr/drivers/crc.h>: crc_begin/update/finish over struct crc_ctx).  NOT
# vendored: the Apache-2.0 zephyr_alif fork's CRC driver targets a fork-private
# API (crc_compute()/struct crc_params, CONFIG_CRC_DRV) that does not exist
# upstream, so it cannot be consumed verbatim -- the register model is instead
# re-authored value-only from the Alif DFP (drivers/include/crc.h + soc.h).
# Polled, memory-mapped block: no hal_alif library, no private upstream context
# header, so no extra include dir is needed.  Binding
# zephyr/dts/bindings/crc/alif,crc.yaml; nodes in the E8 SoC overlay.
# ADR 0017 Tier-1.5 (in-tree-thin over the silicon).
zephyr_library_sources_ifdef(CONFIG_CRC_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/crc/crc_alif.c)

# Alif Ensemble analog comparator class driver (compatible "alif,cmp"), a
# clean-room driver (NOT a vendored fork copy: hal_alif + the available fork
# checkout ship no comparator class driver `.c`, only the binding/nodes/sample).
# Implements the upstream Zephyr v4.4 comparator API over the hal_alif analog_ctrl
# VREF/clock helper library, so the driver selects USE_ALIF_HAL_ANALOG to pull
# that in (shared with ADC_ALIF / DAC_ALIF).  No private upstream context header,
# so no extra include dir is needed.  Binding under
# zephyr/dts/bindings/comparator/; nodes in the E8 SoC overlay.  ADR 0017 Tier-2
# (INTERIM).
zephyr_library_sources_ifdef(CONFIG_CMP_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/comparator/comparator_alif.c)

# Alif Ensemble LPPDM / PDM mic-capture class driver (compatible "alif,alif-pdm"),
# vendored VERBATIM from the Apache-2.0 zephyr_alif fork (drivers/audio/alif_pdm.c).
# Upstream Zephyr v4.4 + hal_alif ship no Alif PDM driver.  Pure CMSIS + Zephyr
# clock_control/pinctrl (no hal_alif library, like flash_mram_alif); implements the
# Zephyr DMIC API.  Binding zephyr/dts/bindings/audio/alif,alif-pdm.yaml + the
# private header zephyr/include/zephyr/drivers/pdm/pdm_alif.h; node in the E8 SoC
# overlay.  ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_ALIF_PDM
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/audio/alif_pdm.c)
if(CONFIG_ALIF_PDM)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma)
if(DEFINED ZEPHYR_ALIF_MODULE_DIR)
  zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()
endif()

# Alif Ensemble DesignWare I2S controller (compatible "snps,designware-i2s"),
# vendored VERBATIM from the Apache-2.0 zephyr_alif fork (drivers/i2s/i2s_dw.c)
# + its private header i2s_dw.h.  Upstream Zephyr v4.4 + hal_alif ship no
# DesignWare I2S driver.  Implements the standard Zephyr I2S API; FIFO/interrupt
# driven (no DMA subsystem dependency -- see CONFIG_I2S_DW).  Binding
# zephyr/dts/bindings/i2s/snps,designware-i2s.yaml; node in the app overlay.
# ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_I2S_DW
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/i2s/i2s_dw.c)
if(CONFIG_I2S_DW)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/i2s)
endif()

# Alif Ensemble UTIMER quadrature decoder (compatible "alif,utimer-qdec"),
# vendored VERBATIM from the Apache-2.0 zephyr_alif fork
# (drivers/sensor/qdec_alif/qdec_alif_utimer.c).  Upstream Zephyr v4.4 + hal_alif
# ship no Alif QDEC driver.  Sensor-class (SENSOR_CHAN_ROTATION), built on the
# hal_alif utimer helpers (USE_ALIF_HAL_UTIMER); binds the "alif,utimer-qdec"
# child + reaches the "alif,utimer" parent via DT_INST_PARENT.  Binding
# zephyr/dts/bindings/sensor/alif,utimer-qdec.yaml.  ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_QDEC_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/sensor/qdec_alif/qdec_alif_utimer.c)

# Alif Ensemble DesignWare SD Host Controller (compatible "snps,dwc-sdhc"),
# vendored VERBATIM from the Apache-2.0 zephyr_alif fork (drivers/sdhc/sdhc_dwc.c
# + its private header sdhc_dwc.h).  Upstream Zephyr v4.4 + hal_alif ship no
# DesignWare SDHC driver.  Standard Zephyr SDHC API; the card's internal
# ADMA2/SDMA engine moves data (no Alif system-DMA dependency).  The optional
# soc_memory_map.h include is gated behind CONFIG_SDHC_DWC_DMA_ADDR_TRANSLATE
# (off), so identity addressing is used and the itcm/dtcm global_base dtsi gap is
# avoided.  Binding zephyr/dts/bindings/sdhc/snps,dwc-sdhc.yaml.  ADR 0017 Tier-2.
zephyr_library_sources_ifdef(CONFIG_SDHC_DWC
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/sdhc/sdhc_dwc.c)
if(CONFIG_SDHC_DWC)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/sdhc)
endif()

# Alif Ensemble CAMERA CAPTURE path -- CPI controller (compatible "alif,cam"),
# DesignWare MIPI CSI-2 bridge (compatible "snps,designware-csi"), DesignWare
# MIPI D-PHY (compatible "snps,designware-dphy") + ON Semi ARX3A0 sensor
# (compatible "onnn,arx3a0"), all vendored from the Apache-2.0 zephyr_alif fork.
# Upstream Zephyr v4.4 + hal_alif ship NONE of these.  The sources, bindings
# (zephyr/dts/bindings/{video,mipi-dphy}/) and DT nodes (E8 SoC overlay) are
# carried in-tree so they survive a `west update`; the TUs build in directly
# when their DT node is enabled (the former ALP_VIDEO_ALIF_BROKEN gate is
# RETIRED -- the video drivers are now PORTED to the v4.4 video API by Alp Lab
# AB; see the per-driver provenance headers).  The video drivers reuse
# upstream's private drivers/video/video_common.c helpers + the public CSI
# tables vendored to zephyr/include/zephyr/drivers/video/video_alif.h;
# soc_memory_map.h resolves via the hal_alif common/include dir
# (CONFIG_RTSS_HE/HP).  Put the vendored public include dir on the path so
# <zephyr/drivers/video/video_alif.h> and <zephyr/drivers/mipi_dphy/dphy_dw.h>
# resolve.  ADR 0017 Tier-2 (INTERIM).  The ISP (isp_pico.c, compatible
# "vsi,isp-pico") rides on the same v4.4 video API + the hal_alif libisp wrapper;
# it is Tier-2 opt-in (CONFIG_ALP_SDK_CAMERA_ALIF_ISP, default n).
# CONFIG_VIDEO_JPEG_HANTRO_VC9000E is included in this guard so the JPEG
# encoder TU (jpeg_hantro_vc9000e.c, below) resolves the vendored
# <zephyr/drivers/video/video_alif.h> (its VIDEO_CID_JPEG_INPUT_BUFFER cid) and
# upstream's private drivers/video/{video_ctrls,video_device}.h (its v4.4
# ctrl-registry port).  ADR 0017 Tier-2 (INTERIM).
if(CONFIG_VIDEO_ALIF_CAM OR CONFIG_VIDEO_MIPI_CSI2_DW OR CONFIG_VIDEO_ARX3A0 OR CONFIG_MIPI_DPHY_DW OR CONFIG_VIDEO_ISP_VSI OR CONFIG_VIDEO_JPEG_HANTRO_VC9000E)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma)
if(DEFINED ZEPHYR_ALIF_MODULE_DIR)
  zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/video)
    # video_alif.c / isp_pico.c use hal_alif's <soc_memory_map.h> (local_to_global
    # for the CPI/ISP AXI buffer addresses).  hal_alif only puts its common/include
    # dir on the path under CONFIG_RTSS_HE/HP (common/CMakeLists.txt); add it here
    # explicitly so the CPI/ISP TUs resolve the header on any Ensemble RTSS build.
    # (jpeg_hantro_vc9000e.c does NOT include soc_memory_map.h, so it stays out
    # of this inner guard.)
    if(CONFIG_VIDEO_ALIF_CAM OR CONFIG_VIDEO_ISP_VSI)
        zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
    endif()
endif()
# Alif Ensemble VeriSilicon Hantro VC9000E JPEG hardware encoder (compatible
# "verisilicon,hantro-vc9000e-jpeg"), vendored from the Apache-2.0 zephyr_alif
# fork (drivers/video/jpeg_hantro_vc9000e.c) @ d8eed1926407087dff150a1c4d25ba586d775746
# (branch main) and PORTED to the v4.4 video API by Alp Lab AB.  Links the
# hal_alif libjpeg_hantro_sw_gcc.a SW helper lib under CONFIG_USE_ALIF_JPEG_SW_LIB
# (libjpeg_hantro_sw_llvm.a in a Clang build, zephyr/patches/hal_alif/0018).
# ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_VIDEO_JPEG_HANTRO_VC9000E
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/jpeg_hantro_vc9000e.c)
# video_alif.c also DEFINES the fourcc_to_plane_size/fourcc_to_numplanes/
# pix_fmt_bpp helpers that isp_pico.c calls (declared extern in
# video_alif.h and used unconditionally, not only on the CPI capture path) --
# so ISP-only builds (CONFIG_VIDEO_ISP_VSI, no alif,cam node) need this TU too,
# not just CONFIG_VIDEO_ALIF_CAM.  DT_INST_FOREACH_STATUS_OKAY(CPI_DEFINE) at
# the bottom of video_alif.c expands to nothing when no alif,cam node is
# enabled, so building it in is a no-op for the CPI device itself.
if(CONFIG_VIDEO_ALIF_CAM OR CONFIG_VIDEO_ISP_VSI)
    zephyr_library_sources(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/video_alif.c)
endif()
zephyr_library_sources_ifdef(CONFIG_VIDEO_MIPI_CSI2_DW
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/video_csi_dw.c)
zephyr_library_sources_ifdef(CONFIG_VIDEO_ARX3A0
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/arx3a0.c)
zephyr_library_sources_ifdef(CONFIG_MIPI_DPHY_DW
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mipi_dphy/dphy_dw.c)
# Alif Ensemble ISP (Pico, compatible "vsi,isp-pico"), vendored from the
# Apache-2.0 zephyr_alif fork + PORTED to the v4.4 video API by Alp Lab AB.  It
# is a video m2m device that links the hal_alif libisp wrapper (the Vivante
# blob, opt-in via USE_ALIF_ISP_LIB).  ADR 0017 Tier-2, opt-in (default n).
zephyr_library_sources_ifdef(CONFIG_VIDEO_ISP_VSI
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/isp_pico.c)

# Raspberry-Pi-style MIPI CSI-2 camera-module sensor drivers -- board-agnostic
# (no Alif/EVK specifics), consumed via a camera shield
# (zephyr/boards/shields/raspberry_pi_camera_module_1,
# zephyr/boards/shields/innomaker_cam_ov9281,
# zephyr/boards/shields/raspberry_pi_global_shutter_camera,
# zephyr/boards/shields/innomaker_cam_imx335) on top of whatever CSI-2 host
# is on the board (e.g. the Alif video_csi_dw.c bridge above).  The first
# three drivers below are alp-sdk-carried (NOT upstream) and use the
# upstream video_common.c CCI helpers (video_read_cci_reg /
# video_write_cci_multiregs*), so the private drivers/video include dir is
# needed here too. innomaker_cam_imx335's driver (CONFIG_VIDEO_IMX335) is
# upstream Zephyr's own drivers/video/imx335.c -- no source/include wiring
# needed here at all, see docs/camera-shields.md's IMX335 driver section.
#
# OV5647 (compatible "ovti,ov5647"): ADR 0017 Tier-1 (upstream-PENDING
# backport of zephyrproject-rtos/zephyr#119301, INTERIM) -- see
# zephyr/drivers/video/ov5647.c for the retirement note.
#
# OV9281 (compatible "ovti,ov9281"): ADR 0017 Tier-1.5 (port of the Apache-2.0
# Espressif esp-video-components esp_cam_sensor ov9281 driver onto the v4.4
# video API), BENCH-VERIFIED 2026-09-21 on an E1M-AEN803 on the E1M-EVK --
# see zephyr/drivers/video/ov9281.c.
#
# IMX296 (compatible "sony,imx296"): ADR-0017-ADJACENT (authored from the
# Sony IMX296 datasheet -- no permissive-licence IMX296 driver exists to
# consume), Stage A + Stage B bench-verified (issue #2287) -- see
# docs/camera-shields.md and zephyr/drivers/video/imx296.c.
if(CONFIG_VIDEO_OV5647 OR CONFIG_VIDEO_OV9281 OR CONFIG_VIDEO_IMX296)
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/video)
endif()
zephyr_library_sources_ifdef(CONFIG_VIDEO_OV5647
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/ov5647.c)
zephyr_library_sources_ifdef(CONFIG_VIDEO_OV9281
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/ov9281.c)
zephyr_library_sources_ifdef(CONFIG_VIDEO_IMX296
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/video/imx296.c)

# Alif Ensemble DISPLAY path -- TES CDC-2.1 (CDC200) DPI/RGB display controller
# (compatible "tes,cdc-2.1"), vendored from the Apache-2.0 zephyr_alif fork
# (drivers/display/display_cdc200.c) + PORTED to the v4.4 display API by Alp Lab
# AB.  Upstream Zephyr v4.4 + hal_alif ship no tes,cdc-2.1 or DPI display
# driver, so the source is carried in-tree to survive a `west update`.  The TU
# uses hal_alif's <soc_memory_map.h> only under CONFIG_FB_USES_DTCM_REGION; a
# framebuffer memory-region in global SRAM needs neither it nor the hal_alif
# common include dir.  ADR 0017 Tier-2 (INTERIM).
if(CONFIG_DISPLAY_CDC200 AND CONFIG_FB_USES_DTCM_REGION)
    zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()
zephyr_library_sources_ifdef(CONFIG_DISPLAY_CDC200
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/display/display_cdc200.c)

# Synopsys DesignWare MIPI-DSI host controller (compatible "snps,designware-dsi"),
# the DSI-TX bridge from the CDC200 DPI source to the shared DesignWare MIPI
# D-PHY (TX role) on the Alif Ensemble E8.  Vendored from the Apache-2.0
# zephyr_alif fork (drivers/mipi_dsi/dsi_dw.c) + PORTED to the v4.4 MIPI-DSI host
# API by Alp Lab AB.  Upstream Zephyr v4.4 has the mipi_dsi bus class but no
# snps,designware-dsi host driver.  ADR 0017 Tier-2 (INTERIM, task #21).
if(CONFIG_MIPI_DSI_DW)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
endif()
zephyr_library_sources_ifdef(CONFIG_MIPI_DSI_DW
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/mipi_dsi/dsi_dw.c)

# TI SN65DSI83 single-channel MIPI DSI-to-FlatLink(LVDS) bridge (compatible
# "ti,sn65dsi83") -- a maintainer-built adapter-PCB bridge chip that lets an
# E1M-EVK DSI connector drive the Riverdi RVT121HVDFWCA0-B native-LVDS panel.
# Authored clean-room against the TI datasheet (SLLSEC1); no upstream Zephyr
# driver, no hal_alif library, and no sdk-alif fork driver exists for this
# part class.  ADR-0017-ADJACENT.  BENCH-UNVERIFIED.
if(CONFIG_SN65DSI83)
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
endif()
zephyr_library_sources_ifdef(CONFIG_SN65DSI83
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/display/display_sn65dsi83.c)
# The init's I2C half + the health pass: the driver's own recovery and the
# bus-owning core's recovery agent (DT node alp,sn65dsi83-recovery) both use it.
if(CONFIG_SN65DSI83 OR CONFIG_SN65DSI83_RECOVERY_AGENT)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/display/sn65dsi83_recovery.c)
endif()
zephyr_library_sources_ifdef(CONFIG_SN65DSI83_RECOVERY_AGENT
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/display/sn65dsi83_recovery_agent.c)

# ADR-0017-ADJACENT glue: the Alif E8 SoC-level setup the MIPI D-PHY and the
# display chain need and no driver performs -- D-PHY clock sources + analog
# power (CGU / VBAT), the CDC200 pixel-clock divider, and the DSI panel
# backlight pad mux.  E8 and E4 (the gate mirrors the GPIO clock-enable glue
# above).  E4: the CGU CLK_ENA (+0x14, DFP AE402FA0E5597 rtss_hp/soc.h:1090) and
# VBAT PWR_CTRL (+0x08, :1151) registers exist at the same CGU_BASE 0x1A602000 /
# VBAT_BASE 0x1A609000, but no E4 source backs the BIT POSITIONS (the DFP header
# has no bitfields): UNVERIFIED-ON-E4 assumption that they match the E8's.
# Customer bench evidence on an E1M-AEN401: the identical local workaround reads
# back CGU CLK_ENA 0x1a602014 = 0xfeb3fff1 and VBAT PWR_CTRL 0x1a609008 =
# 0x03030000, same as the E8 readback.  Only when the D-PHY, DSI or CDC200
# driver is configured, so a CSI-camera build gets the D-PHY power-up too; each hook inside is further
# gated on its DT node being okay.
if((CONFIG_SOC_SERIES_E8 OR CONFIG_SOC_SERIES_E4) AND (CONFIG_MIPI_DPHY_DW OR CONFIG_MIPI_DSI_DW OR CONFIG_DISPLAY_CDC200))
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/soc-bridge/alif/mipi_display_e8.c)
endif()

# Alif Ensemble CAN-FD controller (CAST CAN-CTRL IP, compatible "cast,can",
# CANFD0 base 0x49036000), vendored VERBATIM from the Apache-2.0 zephyr_alif
# fork (drivers/can/can_cast.c + can_cast.h).  Upstream Zephyr v4.4 ships only
# can_mcan.c (Bosch M_CAN), whose register map does NOT match the CAST IP, and
# hal_alif ships no CAN class driver -- so this fork copy is the only Zephyr
# can_* device for the part.  The alp-sdk portable <alp/can.h> backend
# (src/backends/can/zephyr_drv.c) binds it through the alp_can0 alias.  The
# driver is self-contained CMSIS-style register access via DEVICE_MMIO + the
# Zephyr clock_control / pinctrl / can.h class APIs; it needs only the
# soc_common.h supplied by our Ensemble soc-bridge above (no hal_alif lib, no
# extra include path).  Binding under zephyr/dts/bindings/can/cast,can.yaml;
# node in the E8 SoC overlay.  ADR 0017 Tier-2 (INTERIM).
zephyr_library_sources_ifdef(CONFIG_CAN_ALIF_CAST
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/can/can_cast.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_STORAGE_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/storage/sw_fallback.c)
# USB registry sources.  Dispatcher + portable Zephyr backend ship
# unconditionally; sw_fallback gated on CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK
# (native_sim default only: the fallback fakes success, so silicon
# builds must opt in explicitly).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/usb_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/usb/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_USB_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/usb/sw_fallback.c)
# BLE registry sources.  Dispatcher + portable Zephyr backend ship
# unconditionally; sw_fallback gated on CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK
# (native_sim default only: the fallback fakes success, so silicon
# builds must opt in explicitly).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/ble_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ble/zephyr_drv.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_BLE_CC3501E
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ble/cc3501e.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_BLE_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ble/sw_fallback.c)
# Wi-Fi registry sources.  Dispatcher + portable Zephyr backend ship
# unconditionally; sw_fallback gated on CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK
# (native_sim default only: the fallback fakes success, so silicon
# builds must opt in explicitly).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/wifi_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/wifi/zephyr_drv.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_WIFI_CC3501E
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/wifi/cc3501e.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_WIFI_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/wifi/sw_fallback.c)
# MQTT registry sources.  Dispatcher + portable Zephyr backend ship
# unconditionally; sw_fallback gated on CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK
# (native_sim default only: the fallback fakes success, so silicon
# builds must opt in explicitly).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/mqtt_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/mqtt/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_MQTT_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/mqtt/sw_fallback.c)
# mproc registry sources.  The dispatcher owns three handle pools
# (shmem + mbox + hwsem) keyed off the same class registry; the
# portable Zephyr backend covers all three primitives via
# DT_ALIAS(alp_shmemN) / DT_ALIAS(alp_mboxN) / intra-core k_sem
# fallback.  Dispatcher + Zephyr backend ship unconditionally;
# sw_fallback gated on CONFIG_ALP_SDK_MPROC_SW_FALLBACK
# (default y on native_sim only).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/mproc_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/mproc/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_MPROC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/mproc/sw_fallback.c)
# mproc_boot class (alp_mproc_boot_core -- portable peer-core release).
# The dispatcher body + the wildcard NOSUPPORT fallback ride in
# mproc_dispatch.c / mproc/sw_fallback.c above (so it follows
# CONFIG_ALP_SDK_MPROC_SW_FALLBACK; with that off the class section is
# empty and alp_mproc_boot_core reports NOSUPPORT).  The Alif SE-service
# boot authority gates on its Kconfig (HAS_ALIF_SE_SERVICES).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_MPROC_BOOT_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/mproc/alif_se_boot.c)
# Security registry sources.  The dispatcher owns two handle pools
# (hash + AEAD) plus a cached ops pointer for the stateless
# alp_random_bytes fast path; the portable Zephyr backend uses
# PSA Crypto (PSA picks the active SoC's HW accelerator
# transparently via MbedTLS's driver layer).  Dispatcher + Zephyr
# backend ship unconditionally; sw_fallback gated on
# CONFIG_ALP_SDK_SECURITY_SW_FALLBACK (default y on every target: the
# stub returns NOSUPPORT from every op, it never fakes success).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/security_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_MBEDTLS
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/security/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_SECURITY_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/security/sw_fallback.c)

# Refuse the silent MBEDTLS drop (alp-sdk#2995).  Zephyr 4.5's `menuconfig
# MBEDTLS` depends on PSA_CRYPTO, so a conf fragment that says CONFIG_MBEDTLS=y
# without CONFIG_PSA_CRYPTO=y is dropped by Kconfig with only a warning, the
# build still links, and every <alp/security.h> open then fails with "no
# backend".  If any conf file this build read asks for CONFIG_MBEDTLS=y and the
# resolved .config has no MBEDTLS, say so here.
if(NOT CONFIG_MBEDTLS)
    set(_alp_mbedtls_confs ${CONF_FILE} ${EXTRA_CONF_FILE})
    foreach(_alp_conf IN LISTS _alp_mbedtls_confs)
        if(NOT IS_ABSOLUTE "${_alp_conf}")
            set(_alp_conf "${APPLICATION_SOURCE_DIR}/${_alp_conf}")
        endif()
        if(EXISTS "${_alp_conf}")
            file(STRINGS "${_alp_conf}" _alp_mbedtls_req REGEX "^CONFIG_MBEDTLS=y")
            if(_alp_mbedtls_req)
                message(FATAL_ERROR
                    "${_alp_conf} sets CONFIG_MBEDTLS=y but the resolved "
                    "configuration has no MBEDTLS: since Zephyr 4.5 MBEDTLS "
                    "depends on PSA_CRYPTO and Kconfig drops it silently.  Add "
                    "CONFIG_PSA_CRYPTO=y (its Mbed TLS provider selects MBEDTLS).")
            endif()
        endif()
    endforeach()
endif()
# SE-CryptoCell hardware-crypto backend (silicon_ref alif:ensemble:e8,
# priority 110 -- outranks the priority-100 "*" PSA zephyr_drv).  Rides the
# hal_alif SE-service MHUv2 -> SE mailbox the read-only se_service client
# already drives live; RNG via the public se_service_get_rnd_num(), the
# AES/SHA/CMAC/CCM/GCM/ChaCha20/Poly1305 wire requests gated behind the
# generic-send seam (CONFIG_ALP_SDK_SECURITY_SE_CRYPTOCELL_SEND_SEAM).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_SECURITY_SE_CRYPTOCELL
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/security/se_cryptocell.c)
# Update-log surface (<alp/update_log.h>) -- experimental, opt-in.
# Pure engine + software tamper-evident tier + the TF-M secure-service
# client. Gated on CONFIG_ALP_SDK_UPDATE_LOG.  The dispatch owns the
# public surface + the singleton handle; sw_tier registers the universal
# silicon_ref="*" backend; tfm_psa registers only when the build enables
# the TF-M client, and it binds only when a secure owner answers ready().
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_UPDATE_LOG
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log_boot_metadata.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log/engine.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log/sha256.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log/boot_providers.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/update_log/sw_tier.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/update_log/tfm_psa.c)
if(CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_CLIENT OR CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_OWNER)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/update_log/aen_m55_owner.c)
endif()
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_UPDATE_LOG_TFM_PSA_OWNER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/update_log/tfm_psa_secure_owner.c)
# Real boot-metadata providers (issue #263). Mutually exclusive choice in
# gpu2d-update-log.kconfig -- at most one of these compiles the strong
# alp_update_log_boot_metadata_read() that overrides the weak default in
# src/update_log_boot_metadata.c above.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_UPDATE_LOG_BOOT_MCUBOOT
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/update_log/mcuboot_boot_metadata.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_UPDATE_LOG_BOOT_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/update_log/alif_se_boot_metadata.c)
# Audio registry sources.  The dispatcher owns two handle pools
# (alp_audio_in_t + alp_audio_out_t) keyed off the same class
# registry; the portable Zephyr backend wires DMIC input +
# alp_i2s_*-delegated output.  Dispatcher + Zephyr backend ship
# unconditionally; sw_fallback gated on CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK
# (native_sim default only: the fallback fakes success, so silicon
# builds must opt in explicitly).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/audio_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/audio/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_AUDIO_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/audio/sw_fallback.c)
# RPC registry sources.  The dispatcher owns one alp_rpc_channel_t
# pool keyed off the same class registry; the portable Zephyr
# backend carries the ipc_service / RPMsg body + the per-channel
# subscription table + the synchronous-call slot.  Dispatcher +
# Zephyr backend ship unconditionally; sw_fallback gated on
# CONFIG_ALP_SDK_<CLASS>_SW_FALLBACK (native_sim default).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/rpc_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/rpc/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_RPC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/rpc/sw_fallback.c)
# Inference class dispatcher + backends.
# The dispatcher compiles unconditionally so apps that depend on
# the <alp/inference.h> ABI always link cleanly; each backend
# gates on its own Kconfig so builds that don't enable a path
# don't pay its code size.  Vendor-ext bodies under
# src/backends/ext/{renesas,deepx}/inference.c compile
# unconditionally -- they only emit NOSUPPORT + parameter
# validation today, so they pull zero vendor dependencies.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/inference_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/renesas/inference.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/deepx/inference.c)

if(CONFIG_ALP_SDK_INFERENCE_BACKEND_TFLM)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/inference/tflm.cpp)
endif()

if(CONFIG_ALP_SDK_INFERENCE_BACKEND_ETHOS_U_AEN)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/inference/ethos_u_aen.cpp)
endif()

# No Zephyr-side DRP-AI / DEEPX DX-M1 backends -- deliberately.  Both
# engines are driven from the A55/Linux side only (DRP-AI3 via the
# MERA/TVM runtime, DX-M1 via libdxrt over the A55's PCIe); an M-class
# core cannot reach either, so the former NOT_IMPLEMENTED stubs were
# removed instead of blocking TFLM at priority 100 (issues #58/#59).
# The real bodies live in src/yocto/inference_{drpai,deepx}.cpp.

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_INFERENCE_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/inference/sw_fallback.c)
# Camera real backends.  Gate each on its own Kconfig
# opt-in so builds that don't need the Zephyr video subsystem or
# the V2N N44 ISP skeleton don't pay their code size.  The
# wildcard stub stays unconditionally compiled (above) so
# alp_camera_open keeps succeeding on every supported SoC.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/camera/zephyr_video.c)
# Camera supply enable (board.yaml camera_connectors.<CAMn>.enable), driven at
# boot ahead of the video sensor drivers; an empty TU without an enable node.
zephyr_library_sources_ifdef(CONFIG_VIDEO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/camera/camera_enable_init.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CAMERA_V2N_N44_ISP
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/camera/v2n_n44_isp.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CAMERA_ALIF_ISP
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/camera/alif_isp_pico.c)

# v0.2 peripheral wrappers — opt-in per-class so apps that don't use
# a given Zephyr subsystem don't link the wrapper.  Each defaults on
# when its underlying Zephyr driver class is enabled.
# DAC class dispatcher.  Owns the alp_dac_* API surface
# (alp_dac_open / write_mv / read_mv / close) and routes through the
# backend registry.  Backends register under .alp_backends_dac and
# ship from src/backends/dac/*.c.  The dispatcher compiles
# unconditionally (mirrors rtc_dispatch); the zephyr_drv backend
# guards its DT-alias body on CONFIG_DAC internally.  sw_fallback
# is gated on CONFIG_ALP_SDK_DAC_SW_FALLBACK (native_sim default).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/dac_dispatch.c)
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/dac/zephyr_drv.c)

if(CONFIG_ALP_SDK_V2N_SUPERVISOR)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/dac/gd32_bridge.c)
endif()

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_DAC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/dac/sw_fallback.c)

# I3C class dispatcher.  Owns the alp_i3c_* API surface (alp_i3c_open /
# write / read / write_read / close) and routes through the backend
# registry.  Backends register under .alp_backends_i3c and ship from
# src/backends/i3c/*.c.  The dispatcher compiles unconditionally (mirrors
# dac_dispatch); the zephyr_drv backend guards its DT-alias body on
# CONFIG_I3C internally.  sw_fallback is gated on
# CONFIG_ALP_SDK_I3C_SW_FALLBACK (native_sim default).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/i3c_dispatch.c)
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i3c/zephyr_drv.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_I3C_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i3c/sw_fallback.c)

zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/rtc_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_RTC
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/rtc/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_RTC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/rtc/sw_fallback.c)

# E8 LPRTC counter -> calendar shim: backs the alp_rtc_* surface over the
# always-on snps,dw-apb-rtc COUNTER device (lprtc@42000000) -- the E8 has no
# Zephyr-RTC-class peripheral.  Needs the counter subsystem for the device.
if(CONFIG_ALP_SOC_ALIF_ENSEMBLE_E8 AND CONFIG_COUNTER)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/rtc/lprtc_calendar_shim.c)
endif()

zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/wdt_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_WATCHDOG
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/wdt/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_WDT_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/wdt/sw_fallback.c)
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/counter_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_COUNTER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/counter/zephyr_drv.c)

if(CONFIG_ALP_SDK_V2N_SUPERVISOR)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/counter/gd32_bridge.c)
endif()

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_COUNTER_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/counter/sw_fallback.c)
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/qenc_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_GPIO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/qenc/zephyr_drv.c)

# gpio-qdec input-subsystem backend (issue #2095): only meaningful once
# Zephyr's input subsystem is compiled in.  Priority 110 vs zephyr_drv's
# 100 -- see gpio_qdec.c's header comment for the open-time fall-through.
zephyr_library_sources_ifdef(CONFIG_INPUT
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/qenc/gpio_qdec.c)

if(CONFIG_ALP_SDK_V2N_SUPERVISOR)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/qenc/gd32_bridge.c)
endif()

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_QENC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/qenc/sw_fallback.c)
# TMU registry sources.  TMU is handle-less; the dispatcher caches
# the selected backend's ops vtable on first call instead of owning
# a handle pool.  The dispatcher + portable Zephyr/bridge backend ship
# with CONFIG_ALP_SDK_PERIPH_TMU; the libm sw_fallback additionally needs
# CONFIG_ALP_SDK_TMU_SW_FALLBACK (native_sim default).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_PERIPH_TMU
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/tmu_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/tmu/zephyr_drv.c)

if(CONFIG_ALP_SDK_PERIPH_TMU AND CONFIG_ALP_SDK_TMU_SW_FALLBACK)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/tmu/sw_fallback.c)
endif()

# DSP registry sources.  The dispatcher owns one alp_dsp_chain_t
# pool keyed off the dsp class registry; the OS-agnostic CMSIS-DSP /
# portable-radix-2 body lives in src/backends/dsp/sw_fallback.c (no
# separate zephyr_drv exists -- the V2N GD32G5 HW-FFT surfaces via
# wave-2's alp_adc_filter_t / spectrum_t in <alp/adc.h>, not
# through this standalone class, so the SW backend is the
# unconditional production pick today).
#
# Dispatcher + sw_fallback ship unconditionally -- they ARE the
# production code on every SoC.  CONFIG_ALP_SDK_DSP is the opt-in
# feature gate; when off, neither file is linked so the static
# cost (~19 KB per pool slot) is paid only by apps that use the chain
# API.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_DSP
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/dsp_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/dsp/sw_fallback.c)

# The <alp/dsp.h> decimator is standalone portable C (no pool, no backend).
# The chain API needs it, and so does PDM capture: the audio-in backend
# resamples to a rate the mic can't be clocked for (#2134).
if(CONFIG_ALP_SDK_DSP OR CONFIG_ALP_SDK_AUDIO_IN)
    zephyr_library_sources(${ZEPHYR_CURRENT_MODULE_DIR}/src/dsp_decimator.c)
endif()

# The DSP body + stats surface call CMSIS-DSP kernels (arm_rfft_fast_f32,
# arm_mean/rms/min/max/absmax_f32) when the cmsis-dsp module is linked,
# else the portable-C fallbacks.  The plain-CMake build sets this via
# option(ALP_HAS_CMSIS_DSP); mirror it under Zephyr keyed off
# CONFIG_CMSIS_DSP, otherwise the M55 build silently used portable-C even
# with cmsis-dsp present.  board.yaml `libraries: [cmsis_dsp]` enables the
# full component matrix, so TRANSFORM (arm_rfft_*) + STATISTICS (arm_*_f32)
# link cleanly.  (The macro is only consumed inside the CONFIG_ALP_SDK_DSP
# sources above, so enabling cmsis-dsp without the DSP class is inert.)
zephyr_compile_definitions_ifdef(CONFIG_CMSIS_DSP ALP_HAS_CMSIS_DSP=1)

# Portable Madgwick AHRS (<alp/ahrs.h>).  Pure C (libm); opt-in via
# `libraries: [madgwick_ahrs]` (emits CONFIG_ALP_SDK_AHRS).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_AHRS
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/ahrs.c)

# Portable PID control surface (<alp/pid.h>).  Pure C, no vendor deps;
# opt-in via `libraries: [pid]` (emits CONFIG_ALP_SDK_PID).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_PID
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/pid.c)

# System-power-mode surface (<alp/power.h>).  Wired behind
# CONFIG_ALP_SDK_POWER so customers can opt out on builds that
# don't need sleep transitions.  Class dispatcher + wildcard stub
# backend ship unconditionally; the real Zephyr pm_policy_*
# backend rides above the stub at priority 100 on builds that
# link Zephyr's PM subsystem (gated on CONFIG_PM so the
# pm_policy_state_lock_* symbols are visible).  V2N supervisor
# CMD_POWER_MODE_SET routes through the Renesas vendor-ext body
# whenever CONFIG_ALP_SDK_V2N_SUPERVISOR=y.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_POWER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/power_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/zephyr_stub.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_POWER_PM_POLICY
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/zephyr_pm_policy.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_POWER_EXT_RENESAS
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/ext/renesas/power.c)
# SoM power-domain runtime (#2784): registry + quiesce/restore + the BKRAM
# record store, and the thin adapters that route a domain through the driver
# that owns it.  The adapters build only with the driver they wrap.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_SOM_POWER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_record.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_pinctrl.c)
if(CONFIG_ALP_SDK_SOM_POWER AND CONFIG_ALP_SDK_CHIP_CC3501E)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_cc3501e.c)
endif()
if(CONFIG_ALP_SDK_SOM_POWER AND CONFIG_ALP_SDK_CHIP_TMP112)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_tmp112.c)
endif()
if(CONFIG_ALP_SDK_SOM_POWER AND CONFIG_ALP_SDK_CHIP_RV3028C7)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_rv3028.c)
endif()
if(CONFIG_ALP_SDK_SOM_POWER AND CONFIG_OSPI_ALIF)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/som_power_flash.c)
endif()

# Alif Secure Enclave STOP / STANDBY backend for the E8 M55-HE and M55-HP (#2784, U7),
# registered for alif:ensemble:e8 in the "power" class.  EXPERIMENTAL, off by
# default; alif_se_power_hw.c is the only file that touches registers.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_POWER_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/alif_se_power.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/alif_se_power_hw.c)

# Operating-point-profile class ("power_profile", handle-less).  The
# dispatcher body + the wildcard NOSUPPORT stub ride in
# power_dispatch.c / power/zephyr_stub.c above (same ALP_SDK_POWER
# gate, so the class section is populated whenever the dispatcher is).
# The Alif SE aiPM backend gates on its Kconfig (HAS_ALIF_SE_SERVICES).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_POWER_PROFILE_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/power/alif_se_profile.c)

# Display class dispatcher + stub backend.  The dispatcher and the
# wildcard stub ship unconditionally so alp_display_open keeps
# linking (and degrading cleanly) on every supported SoC; the real
# Zephyr display driver-class wrapper is gated on its Kconfig
# (default y when CONFIG_DISPLAY provides the display_* symbols).
# Vendor-specific paths (V2N DSI / parallel-RGB, Alif LCD-IF) still
# land per issue #23.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/display_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/display/zephyr_stub.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_DISPLAY_ZEPHYR_DRV
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/display/zephyr_drv.c)

# <alp/gui.h> LVGL bridge.  OS-agnostic (no Zephyr/vendor headers), so
# compiled unconditionally like cap_helpers.c; the TU itself picks
# between the real LVGL v9 hand-off and the guard-clause degrade on
# ALP_HAS_LVGL (see src/gui_lvgl.c's header), so the symbol always
# links.  CONFIG_ALP_SDK_HAS_LVGL (zephyr/kconfigs/hw-info.kconfig,
# default y when CONFIG_LVGL=y) is the Kconfig source of truth; mirror
# it into the ALP_HAS_LVGL compile define app-wide (not just this
# library) via zephyr_compile_definitions_ifdef, so <alp/gui.h> itself
# -- included directly by application code, not just this TU -- also
# sees ALP_HAS_LVGL and pulls in <lvgl.h>.
zephyr_compile_definitions_ifdef(CONFIG_ALP_SDK_HAS_LVGL ALP_HAS_LVGL=1)
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/gui_lvgl.c)

# 2D graphics accelerator surface (<alp/gpu2d.h>).  The class
# dispatcher ships whenever the surface is enabled; the portable
# software fallback (sw_fallback.c -- the priority-0 wildcard that
# does real CPU fill/blit/blend) is gated on its own opt-in so it
# always builds on native_sim.  The Alif D/AVE 2D real backend is
# gated on the proprietary Dave2D pack being on the include path
# (BENCH-UNVERIFIED, never built on native_sim).
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_GPU2D
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/gpu2d_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_GPU2D_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpu2d/sw_fallback.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_GPU2D_ALIF_DAVE2D
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpu2d/alif_dave2d.c)

# gfx_compat -- maintainer-written in-tree shim (west.yml documents it
# ships at src/lib/gfx_compat/, no west pin).  A native library apps
# call directly (`#include "gfx_compat.h"`), NOT an <alp/gpu2d.h>
# backend -- unrelated to the class dispatcher above.  Compiled
# whenever CONFIG_ALP_GFX_COMPAT_SW is on (see
# src/lib/gfx_compat/Kconfig, default y); the include dir is
# published unconditionally so the header always resolves even if a
# future HW-backend Kconfig replaces the SW default.
add_subdirectory(${ZEPHYR_CURRENT_MODULE_DIR}/src/lib/gfx_compat
    ${CMAKE_CURRENT_BINARY_DIR}/alp_sdk_gfx_compat)

# Runtime hardware-info reader (EEPROM manifest + BOARD_ID ADC).
# v0.3 stub returns NOSUPPORT; v0.3.x fills in the real impl.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_HW_INFO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/hw_info_zephyr.c)

# <alp/temperature.h> -- on-module ambient-temperature read.  No dedicated
# Kconfig: this file gates itself internally on CONFIG_SENSOR + the
# `alp-temp0` DT alias's own status, so it ships unconditionally on
# Zephyr (issue #2066) and every build without that alias just takes the
# ALP_ERR_NOSUPPORT branch.  Zephyr-ONLY -- it binds through Zephyr's own
# devicetree/sensor API with no portable fallback, so baremetal gets
# src/common/stub/stub_temperature.c and Yocto gets
# src/yocto/temperature_yocto.c instead (see that file + this one's
# header comment for why this differs from hw_info_zephyr.c above, which
# IS shared with plain CMake).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/temperature_zephyr.c)

# SoC-identity class ("soc_info" -- the alp_soc_info_read /
# alp_soc_secure_fw_ping half of <alp/hw_info.h>).  Dispatcher +
# wildcard sw_fallback ship unconditionally: the dispatcher stamps the
# build-time soc_ref on every build (native_sim included) and the
# fallback keeps the class section populated.  The Alif SE-service
# identity backend gates on its Kconfig (HAS_ALIF_SE_SERVICES).
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/soc_info_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/soc_info/sw_fallback.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_SOC_INFO_ALIF_SE
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/soc_info/alif_se.c)

# Chip drivers — gated on per-chip Kconfig so blocks that don't use a
# given chip don't pay its code size.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_LSM6DSO
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/lsm6dso/lsm6dso.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_SSD1306
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ssd1306/ssd1306.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_BLOCK_BUTTON_LED
    ${ZEPHYR_CURRENT_MODULE_DIR}/blocks/button_led/button_led.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_BME280
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/bme280/bme280.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_LIS2DW12
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/lis2dw12/lis2dw12.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_SSD1331
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ssd1331/ssd1331.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_OV5640
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ov5640/ov5640.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_BLOCK_PDM_MIC
    ${ZEPHYR_CURRENT_MODULE_DIR}/blocks/pdm_mic/pdm_mic.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ICM42670
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/icm42670/icm42670.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_BMI323
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/bmi323/bmi323.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_BMP581
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/bmp581/bmp581.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_CC3501E
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_core.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_diag.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_wifi.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_sockets.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_ble.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_gpio.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_spi.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_camera.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_power.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_ota.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cc3501e/cc3501e_events.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TMP112
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tmp112/tmp112.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_RV3028C7
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/rv3028c7/rv3028c7.c)
if(CONFIG_ALP_SDK_CHIP_OPTIGA_TRUST_M)
    # The driver runs Infineon's host library (#1164).
    include(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/optiga-trust-m/sources.cmake)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/chips/optiga_trust_m/optiga_trust_m.c
        ${ALP_OPTIGA_SOURCES})
    zephyr_library_include_directories(${ALP_OPTIGA_INCLUDE_DIRS})
    zephyr_library_compile_definitions(${ALP_OPTIGA_DEFINES})
endif()
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_EEPROM_24C128
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/eeprom_24c128/eeprom_24c128.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_CAM_MUX_PI3WVR626
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/cam_mux_pi3wvr626/cam_mux_pi3wvr626.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TCAL9538
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tcal9538/tcal9538.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TAS2563
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tas2563/tas2563.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_INA228
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ina228/ina228.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_INA236
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ina236/ina236.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ACT8760
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/act8760/act8760.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_DA9292
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/da9292/da9292.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TPS628640
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tps628640/tps628640.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_PI3DBS12212
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/pi3dbs12212/pi3dbs12212.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_GD32G553
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/gd32g553/gd32g553.c)
# gd32g553_ota_image_crc32() -- kept out of the Zephyr-agnostic chip driver
# TU above; HW (Alif E8 CRC engine, CONFIG_CRC_ALIF) + SW dual path, SW
# always available.  See src/zephyr/gd32g553_ota_crc_zephyr.c.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_GD32G553
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/gd32g553_ota_crc_zephyr.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_RTL8211FDI
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/rtl8211fdi/rtl8211fdi.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_CLK_5L35023B
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/clk_5l35023b/clk_5l35023b.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MURATA_LBEE5HY2FY
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/murata_lbee5hy2fy/murata_lbee5hy2fy.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_DEEPX_DXM1
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/deepx_dxm1/deepx_dxm1.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_GD32_SWD
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/gd32_swd/gd32_swd.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/gd32_swd_pads.c)

# v0.5 §D.AI batch -- 18 vision / display / accelerator chips.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_OV2640
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ov2640/ov2640.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_OV5645
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ov5645/ov5645.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_OV7670
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ov7670/ov7670.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_OV9281
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ov9281/ov9281.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_AR0234
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ar0234/ar0234.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_IMX219
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/imx219/imx219.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_IMX477
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/imx477/imx477.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_GC2145
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/gc2145/gc2145.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TI_DS90UB953_954
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ti_ds90ub953_954/ti_ds90ub953_954.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MAXIM_MAX9295_9296
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/maxim_max9295_9296/maxim_max9295_9296.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ST7789
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/st7789/st7789.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ILI9341
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ili9341/ili9341.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ILI9488
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ili9488/ili9488.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_RA8875
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ra8875/ra8875.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_SH1106
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/sh1106/sh1106.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_IL3820
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/il3820/il3820.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_GDEW0154T8
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/gdew0154t8/gdew0154t8.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_HAILO_8L
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/hailo_8l/hailo_8l.c)

# v0.5 §D.industrial batch -- 18 industrial sensing / control chips.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_BMP390
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/bmp390/bmp390.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MS5611
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ms5611/ms5611.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_LPS22HB
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/lps22hb/lps22hb.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_VL53L1X
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/vl53l1x/vl53l1x.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_VL53L5CX
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/vl53l5cx/vl53l5cx.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_A02YYUW
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/a02yyuw/a02yyuw.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_DRV8833
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/drv8833/drv8833.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_DRV8825
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/drv8825/drv8825.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TMC2209
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tmc2209/tmc2209.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_A4988
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/a4988/a4988.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_AS5048A_B
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/as5048a_b/as5048a_b.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MT6701
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/mt6701/mt6701.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_HX711
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/hx711/hx711.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MAX31855
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/max31855/max31855.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MAX31865
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/max31865/max31865.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TSL2591
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tsl2591/tsl2591.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_QMC5883L
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/qmc5883l/qmc5883l.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_VEML7700
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/veml7700/veml7700.c)

# v0.5 §D.iot batch -- 9 IoT / connectivity chips.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_QUECTEL_BG95
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/quectel_bg95/quectel_bg95.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_QUECTEL_BG77
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/quectel_bg77/quectel_bg77.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_UBLOX_SARA_R5
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ublox_sara_r5/ublox_sara_r5.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_SEMTECH_SX1262
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/semtech_sx1262/semtech_sx1262.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_SEMTECH_SX1276
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/semtech_sx1276/semtech_sx1276.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_UBLOX_NEO_M9N
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ublox_neo_m9n/ublox_neo_m9n.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_UBLOX_MAX_M10S
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ublox_max_m10s/ublox_max_m10s.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ATGM336H
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/atgm336h/atgm336h.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ATECC608B
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/atecc608b/atecc608b.c)

# v0.5 §D.audio batch -- 6 audio chips.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ICS_43434
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/ics_43434/ics_43434.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_INMP441
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/inmp441/inmp441.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_WM8960
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/wm8960/wm8960.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_TLV320AIC3204
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/tlv320aic3204/tlv320aic3204.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_MAX98357A
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/max98357a/max98357a.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CHIP_ES8388
    ${ZEPHYR_CURRENT_MODULE_DIR}/chips/es8388/es8388.c)

# V2N supervisor singleton -- the lazy-init GD32G553 ctx the portable
# PWM/ADC/DAC/QENC/COUNTER backends dispatch through on V2N.  The
# .c file emits NOSUPPORT stubs when CONFIG_ALP_SDK_V2N_SUPERVISOR=n
# so the backends compile unconditionally.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/v2n_supervisor.c
)

# No V2N DEEPX rail-mgmt auxiliary here: U-Boot's board_late_init() (see
# meta-alp-sdk/recipes-bsp/u-boot/u-boot/
# 0004-rzv2n-dev-ALP-E1M-DEEPX-rail-bringup.patch) is the sole owner of
# the DA9292 PMIC and of P64/P65 -- RIIC8/BRD_I2C is Cortex-A55/Linux-
# exclusive, so the CM33 must never bring this rail up itself.

# LwRB: publish the vendor stub headers on the include path so SDK
# code compiles against <lwrb/lwrb.h> regardless of whether the
# upstream MaJerle/lwrb module is on the workspace.  When the
# `extras-lwrb-nanopb` group is enabled the upstream sources end up at
# modules/lib/lwrb/src/include/ and (once registered as a Zephyr
# module via EXTRA_ZEPHYR_MODULES) win the include search ahead of
# our stub; the ABI is identical so the SDK source is unchanged
# across the swap.  Interim/deferred as of v0.9 -- no committed
# release date for the swap.
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/lwrb/include)

# Compile our in-tree LwRB stub impl whenever the upstream module is
# *not* present on the workspace.  ZEPHYR_LWRB_MODULE_DIR is set by
# Zephyr's module-resolution pass when modules/lib/lwrb is picked up;
# absent that, we provide the lwrb_write/read/peek/skip/advance/get_*
# symbols ourselves.
if(NOT DEFINED ZEPHYR_LWRB_MODULE_DIR)
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/lwrb/src/lwrb_stub_impl.c
    )
endif()

zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/include)
# alp-sdk-owned dt-bindings headers (e.g. clock/alif-ensemble-clocks-ext.h,
# timer/alif_utimer.h) live under zephyr/include and are #included by C drivers
# (the utimer PWM/counter drivers), not just by DTS -- put the dir on the C path.
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/dma)
if(DEFINED ZEPHYR_ALIF_MODULE_DIR)
  zephyr_include_directories(${ZEPHYR_ALIF_MODULE_DIR}/common/include)
endif()
# src/common holds the internal mproc framing helper that tests
# include directly to cover encode/decode without a real mbox peer.
# Header path is `proto/alp_mproc_frame.h` so apps that don't opt in
# never see new symbols pollute the include namespace.
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/src/common)
zephyr_library_include_directories(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/inference
)

# nanopb placeholder framing for <alp/mproc.h>.  Always compiled so
# the failure-path tests link; only invoked at runtime when
# CONFIG_ALP_SDK_MPROC_NANOPB_FRAMING=y.  Replaced by the
# nanopb-generated codec when the `extras-lwrb-nanopb` west group
# lands -- interim/deferred as of v0.9, no committed release date.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/proto/alp_mproc_frame.c
)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/nanopb/include)

# Header-only 3p libraries vendored in-tree (Task 0 of the
# 3p-library-examples batch) because the west topdir workspace this
# SDK builds against cannot fetch a worktree-only west.yml pin (see
# vendors/{etl,fmt,doctest,jsmn,minimp3}/README.md).  Each profile
# header directory is also added so `#include "etl_profile.h"` /
# `#include "fmt_config.h"` / `#include "doctest_config.h"` resolve
# ahead of any app-local default (metadata/library-profiles/README.md's
# "profile wins over upstream defaults" contract).  jsmn + minimp3
# already carry an `extras-tier1` west pin (unfetched in this
# workspace) -- vendored the same way since both are genuinely
# single-header libraries; no profile header exists for either (their
# `libraries:` Kconfig entry is pure-SW, no tunable defines).
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/etl/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/metadata/library-profiles/etl)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/fmt/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/metadata/library-profiles/fmt)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/doctest/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/metadata/library-profiles/doctest)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/jsmn/include)
zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/minimp3/include)

# u8g2's minimal core draw-pipeline subset (vendors/u8g2/README.md --
# no zephyr/module.yml upstream, same "genuinely single-header-free but
# small" case as the header-only libs above, except this one needs
# compiled sources). Gated on CONFIG_ALP_SDK_U8G2_VENDORED_CORE, NOT
# CONFIG_ALP_U8G2_SW_BLIT -- the latter `default y`s for EVERY build
# (a fallback-capability marker, true whether or not an app selected
# u8g2), so gating real compiled sources on it broke every other
# example's link (undefined `u8x8_*`/`u8g2_*` symbols never called, but
# worse: it also silently pulled Catch2's C++ TU into C-only apps
# before this was caught -- see the Kconfig symbol's help text). Only
# a slice with `libraries: [u8g2]` sets CONFIG_ALP_SDK_U8G2_VENDORED_CORE
# (scripts/alp_project_emit.py's `_LIBRARY_KCONFIG["u8g2"]`);
# examples/display/u8g2-oled-draw is the first (and so far only)
# consumer.
zephyr_include_directories_ifdef(CONFIG_ALP_SDK_U8G2_VENDORED_CORE
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc
)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_U8G2_VENDORED_CORE
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8x8_setup.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8x8_display.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8x8_8x8.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_setup.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_buffer.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_hvline.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_ll_hvline.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_box.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_font.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_kerning.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/u8g2/csrc/u8g2_intersection.c
)

# AWS IoT / Azure IoT embedded-C SDKs: west-pinned sources (group
# `extras-cloud`), in-tree glue under vendors/{aws-iot,azure-iot}/.  Each is
# its own zephyr library in a subdirectory so zephyr_library_named() does not
# redirect this file's later zephyr_library_sources() calls.
if(CONFIG_ALP_AWS_IOT)
    add_subdirectory(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/aws-iot
                     ${CMAKE_CURRENT_BINARY_DIR}/vendors/aws-iot)
endif()
if(CONFIG_ALP_AZURE_IOT)
    add_subdirectory(${ZEPHYR_CURRENT_MODULE_DIR}/vendors/azure-iot
                     ${CMAKE_CURRENT_BINARY_DIR}/vendors/azure-iot)
endif()

# Catch2's amalgamated single-TU distribution (vendors/catch2/README.md
# -- no zephyr/module.yml upstream, same case as u8g2 above). Gated on
# CONFIG_ALP_SDK_CATCH2_VENDORED, NOT CONFIG_ALP_CATCH2_SW (see the
# u8g2 comment above -- same `default y`-for-every-build trap, except
# for Catch2 it's worse: a C-only app unconditionally picking up a C++
# TU needing `operator new`/`operator delete` fails EVERY plain-C
# example's link, not just this one). Only a slice with
# `libraries: [catch2]` sets CONFIG_ALP_SDK_CATCH2_VENDORED
# (scripts/alp_project_emit.py's `_LIBRARY_KCONFIG["catch2"]`);
# examples/testing/catch2-selftest is the first (and so far only)
# consumer.
zephyr_include_directories_ifdef(CONFIG_ALP_SDK_CATCH2_VENDORED
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/catch2/include
)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CATCH2_VENDORED
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/catch2/src/catch_amalgamated.cpp
)
# Clang also warns where a float is passed to a double parameter, which GCC
# does not, and twister builds with -Werror (#3270).
set_source_files_properties(
    ${ZEPHYR_CURRENT_MODULE_DIR}/vendors/catch2/src/catch_amalgamated.cpp
    PROPERTIES COMPILE_OPTIONS -Wno-double-promotion
)
# Mirrors examples/testing/catch2-selftest/CMakeLists.txt's
# target_compile_definitions(app ...) -- both catch_amalgamated.cpp
# (compiled here, into the alp-sdk module library) and the app's own
# main.cpp (which #includes catch_amalgamated.hpp) must see the SAME
# macro state, or the two TUs parse the shared header differently
# (ODR risk). See that CMakeLists.txt's comment for what each macro
# does.
zephyr_library_compile_definitions_ifdef(CONFIG_ALP_SDK_CATCH2_VENDORED
    CATCH_AMALGAMATED_CUSTOM_MAIN
    CATCH_CONFIG_NO_POSIX_SIGNALS
)

# Instance-capability helpers (<alp/cap_instance.h>).  Hand-written
# runtime logic that does not depend on per-SoC metadata; always
# compiled so any subsystem can call alp_capabilities_has().
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/cap_helpers.c
)

# Sleep-poll close for blocking-op handle pools (issue #629). Out-of-line
# body for alp_slot_claim.h's alp_handle_begin_close_blocking() -- ships
# unconditionally alongside the header so any dispatcher below that
# #includes alp_slot_claim.h (ble/mqtt/wifi/camera/mproc/usb today) can
# call it.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/alp_slot_claim.c
)

# .alpmodel package reader (<alp/model.h>).  OS-agnostic read-side
# parser (24-byte header + zcbor manifest decode + blob table).
# Gated on CONFIG_ALP_SDK_MODEL_READER, which selects ZCBOR.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_MODEL_READER
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/alp_model.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/common/alp_model_loader.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/inference/alp_model_select.c
)
# SoM inference.auto_order (string Kconfig emitted by the orchestrator) ->
# the one define name every OS build uses for the .alpmodel AUTO tiebreak.
if(CONFIG_ALP_SDK_MODEL_READER AND CONFIG_ALP_SDK_INFERENCE_AUTO_ORDER)
    zephyr_library_compile_definitions(
        ALP_SDK_INFERENCE_AUTO_ORDER="${CONFIG_ALP_SDK_INFERENCE_AUTO_ORDER}")
endif()

# Backend registry selector (<alp/backend.h>).  Walks the per-class
# linker sections emitted by ALP_BACKEND_REGISTER + ALP_BACKEND_DEFINE_CLASS
# to find the best-matching backend for the active silicon_ref.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backend.c
)
# Declare the custom alp_backends_* / alp_backend_classes sections in
# the rodata region.  Required on real boards: Zephyr's ld-script
# targets link with --orphan-handling=warn + --fatal-warnings, so the
# registry sections MUST be placed explicitly (native_sim's host
# linker script auto-places them as orphans, which is why this never
# surfaced in CI).  See the maintenance note in the snippet: one line
# per backend class.
zephyr_linker_sources(ROM_SECTIONS
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/linker/alp-backend-sections.ld)

# I2C class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_I2C_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/i2c_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_I2C
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i2c/zephyr_drv.c)
# Register-file I2C target helper (<alp/i2c_regfile.h>).  Pure layer
# over alp_i2c_target_open; OS-agnostic, so compiled unconditionally
# like cap_helpers.c.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/i2c_regfile.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_I2C_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i2c/sw_fallback.c)
# SPI class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_SPI_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/spi_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_SPI
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/spi/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_SPI_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/spi/sw_fallback.c)
# UART class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_UART_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/uart_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_SERIAL
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/uart/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_UART_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/uart/sw_fallback.c)
# GPIO class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_GPIO_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/gpio_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_GPIO
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/zephyr_drv.c)
# Tier-1.5 glue: pad input-buffer (REN) enable for portable GPIO / qenc inputs on
# Alif Ensemble (#2808).  Ensemble only; native_sim tests supply their own.
if(CONFIG_ALP_GPIO_PAD_INPUT AND (CONFIG_SOC_FAMILY_ENSEMBLE OR CONFIG_SOC_FAMILY_ENSEMBLE_RTSS))
    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/gpio_pad_alif.c)
endif()
# CC3501E GPIO proxy: routes proxied IOs through the inter-chip bridge,
# delegates the rest to zephyr_drv.  AEN-only (CONFIG_ALP_SDK_GPIO_CC3501E_PROXY).
# cc3501e_proxy_routes_weak.c is the WEAK empty route-table default, split
# into its own TU so cc3501e_proxy.c never sees a same-TU `const` definition
# to constant-fold a board's strong override away at -Os (issue #1860).
# cc3501e_rev_dependent_pins.c is the SDK-owned (never board-overridden)
# generated revision-dependent pin list with its route table per hw_rev
# (scripts/gen_cc3501e_gpio_routes.py, issues #2144 and #3162) -- identical
# on every AEN board, so unlike the weak file
# above it compiles whenever the proxy is compiled, not per board.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_GPIO_CC3501E_PROXY
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/cc3501e_proxy.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/cc3501e_proxy_routes_weak.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/cc3501e_rev_dependent_pins.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_GPIO_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/sw_fallback.c)
# PWM class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_PWM_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/pwm_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_PWM
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/pwm/zephyr_drv.c)
# V2N drives zero native E1M PWMs -- all eight route through the
# GD32G553 supervisor MCU.  SoC-gated like the adc bridge so it links
# only on the V2N target (where the supervisor symbols exist).
zephyr_library_sources_ifdef(CONFIG_ALP_SOC_RENESAS_RZV2N_N44
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/pwm/gd32_bridge.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_PWM_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/pwm/sw_fallback.c)
# I2S class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_I2S_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/i2s_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_I2S
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i2s/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_I2S_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i2s/sw_fallback.c)
# CAN class dispatcher + backends.
# The dispatcher and zephyr_drv backend compile unconditionally;
# sw_fallback is gated on CONFIG_ALP_SDK_CAN_SW_FALLBACK.
zephyr_library_sources(
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/can_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_CAN
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/can/zephyr_drv.c)

zephyr_library_sources_ifdef(CONFIG_ALP_SDK_CAN_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/can/sw_fallback.c)
# ADC class dispatcher.  Owns the one-shot alp_adc_* API surface
# (alp_adc_open / read_raw / read_uv / close / capabilities) and
# routes through the backend registry.  Backends register under
# .alp_backends_adc and ship from src/backends/adc/*.c.
#
# Streaming (alp_adc_stream_*) lives in src/zephyr/peripheral_adc.c;
# both files coexist under the same Kconfig because they implement
# different API surfaces and share no symbols.
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_PERIPH_ADC
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/adc_dispatch.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/zephyr/peripheral_adc.c)

# ADC backends.  Each registers itself into .alp_backends_adc via
# ALP_BACKEND_REGISTER.  SoC-gated so unused vendor code is
# tree-shaken from the build.
#
# zephyr_drv is the portable wildcard backend (alp-adcN alias ->
# "alp,adc-input" consumer -> adc_channel_setup_dt / adc_read).  A
# vendor exact-match at the same priority still wins the registry
# tiebreak (see alp_backend_select), so compiling it wherever the
# Zephyr ADC subsystem is on is safe -- it only answers when no
# vendor backend matches the active SoC.
zephyr_library_sources_ifdef(CONFIG_ADC
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/zephyr_drv.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SOC_ALIF_ENSEMBLE_E7
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/alif_e7.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SOC_ALIF_ENSEMBLE_E8
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/alif_e8.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SOC_RENESAS_RZV2N_N44
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/gd32_bridge.c)
zephyr_library_sources_ifdef(CONFIG_ALP_SDK_ADC_SW_FALLBACK
    ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/sw_fallback.c)

# Alif Ensemble xHCI USB host (UHC) driver skeleton -- BENCH-GATED.
# All host bring-up paths are marked TODO(aen401-bench); the driver compiles
# and links but does not drive hardware.  The xHCI register map (§5.3 cap
# regs) and DWC3 G*-register init are grounded from the Alif DFP soc.h
# (USB_BASE 0x48200000 / USB_IRQ_IRQn 101 / GCTL 0xC110) and the xHCI spec.
# uhc_common.h is a private Zephyr header; expose drivers/usb/uhc so the
# driver can include it (the eth_dwmac_alif + i2s_dw precedents).
# Binding: zephyr/dts/bindings/usb/alif,xhci-uhc.yaml.
# ADR 0017 Tier-1.5 (in-tree clean-room skeleton; no fork copy exists).
zephyr_library_sources_ifdef(CONFIG_UHC_XHCI_ALIF
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/usb/uhc/uhc_xhci_alif.c
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/usb/uhc/xhci_core.c)
if(CONFIG_UHC_XHCI_ALIF)
    zephyr_include_directories(${ZEPHYR_BASE}/drivers/usb/uhc)
endif()

# Ilitek ILI251x capacitive touch controller (compatible "ilitek,ili251x"),
# ILI2511 on the Riverdi RVT121HVDFWCA0-B panel -- ADR-0017-ADJACENT, no
# upstream/fork/HAL driver to consume, clean-room from protocol facts, see
# zephyr/drivers/input/input_ili251x.c for the full STATUS block. Board-unique
# carrier driver, not part of the portable <alp/*> surface. The report parser
# lives in a sibling header (input_ili251x_report.h) so it is host-testable
# without a devicetree-instantiated device -- see tests/unit/input_ili251x_report.
zephyr_library_sources_ifdef(CONFIG_INPUT_ILI251X
    ${ZEPHYR_CURRENT_MODULE_DIR}/zephyr/drivers/input/input_ili251x.c)

# Weak-RNG refusal for mbedTLS' PSA crypto core (issues #2173, #2192).
# CONFIG_ALP_SDK_MBEDTLS_WEAK_RNG is y when this build compiles the PSA core
# against a generator Zephyr itself documents as not random -- no entropy
# driver at all (TEST_RANDOM_GENERATOR), or a fake one that admits it in its
# own Kconfig help.  Kconfig cannot refuse a configuration, so the refusal
# lives here: without it the AEN TLS and OTA examples build, link, run and
# derive session keys from a predictable source, with nothing but a boot-log
# WARNING between that and a shipped product.
if(CONFIG_ALP_SDK_MBEDTLS_WEAK_RNG AND NOT CONFIG_ALP_SDK_ALLOW_TEST_ENTROPY)
    message(FATAL_ERROR
        "${BOARD} builds mbedTLS' PSA crypto core with no cryptographically "
        "secure random source: CONFIG_CSPRNG_ENABLED is not set, or the only "
        "entropy driver in this build declares itself a fake. TLS would "
        "negotiate and derive key material from a predictable generator.\n"
        "  Fix it: bind a real entropy driver for this target. Alif Ensemble "
        "E8 boards get the Secure Enclave TRNG (&se_trng, "
        "CONFIG_ENTROPY_ALIF_SE) as zephyr,entropy by default -- if this "
        "fires there, something disabled it or ENTROPY_GENERATOR (issue "
        "#2192).\n"
        "  Or, for a simulator, a test, or a bench-only bring-up image that "
        "never ships, acknowledge it explicitly with "
        "CONFIG_ALP_SDK_ALLOW_TEST_ENTROPY=y.")
endif()

# <alp/testing/*> virtual-backend test doubles (epic #610).  Hard-gated
# on CONFIG_ZTEST at the Kconfig layer (zephyr/kconfigs/testing.kconfig);
# FATAL_ERROR here too so a workspace that somehow forces
# CONFIG_ALP_SDK_TESTING=y without ZTEST fails the build loudly instead
# of silently shipping a priority-255 wildcard backend that would
# hijack every real board's peripheral selection.
if(CONFIG_ALP_SDK_TESTING)
    if(NOT CONFIG_ZTEST)
        message(FATAL_ERROR
            "CONFIG_ALP_SDK_TESTING requires CONFIG_ZTEST -- the "
            "<alp/testing/*> doubles register priority-255 wildcard "
            "backends that must never ship in a non-test image.")
    endif()

    # include-testing/ is a SEPARATE include root from the public SDK
    # (${ZEPHYR_CURRENT_MODULE_DIR}/include, added unconditionally
    # above) -- only test builds see <alp/testing/*>.
    zephyr_include_directories(${ZEPHYR_CURRENT_MODULE_DIR}/include-testing)

    zephyr_library_include_directories(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/testing)

    zephyr_library_sources(
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/testing/virtual_clock.c
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/testing/instance_table.c
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/testing/reset_registry.c)

    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_GPIO
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/gpio/testing_drv.c)

    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_UART
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/uart/testing_drv.c)

    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_I2C
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/i2c/testing_drv.c)

    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_SPI
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/spi/testing_drv.c)
    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_ADC
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/adc/testing_drv.c)
    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_CAN
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/can/testing_drv.c)
    zephyr_library_sources_ifdef(CONFIG_ALP_SDK_TESTING_STORAGE
        ${ZEPHYR_CURRENT_MODULE_DIR}/src/backends/storage/testing_drv.c)
endif()

# ---------------------------------------------------------------------------
# Alp-maintainer strict-warning profile (issue #634).
#
# Applied PER-SOURCE-FILE, not with a blanket zephyr_library_compile_options()
# -- the alp_sdk zephyr_library above also carries the Alp-authored driver
# glue under zephyr/drivers/** and the zephyr/soc-bridge/** vendor bridge
# copy (both ADR 0017 Tier-1.5/Tier-2, deliberately kept in their upstream
# Zephyr driver style, never this SDK's own house style -- see
# applying-the-alp-sdk-c-house-style).  A target-wide
# zephyr_library_compile_options() would strict-warn (and, with
# CONFIG_ALP_SDK_WERROR, hard-error) that vendor-shaped code too, which
# breaks the "vendored/upstream code never gets -Werror" rule this profile
# exists to uphold.  Restricting COMPILE_OPTIONS to every source under this
# module's own src/ tree keeps the profile first-party-only.  Must run
# after every zephyr_library_sources()/_ifdef() call above so
# target_property(... SOURCES) sees the complete list.
#
# The flag SET is deliberately a reduced "core" subset of the plain-CMake
# alp_sdk_warnings profile (cmake/alp-sdk-warnings.cmake), not the full
# 12-flag list -- confirmed empirically (issue #634) against a spread of
# first-party TUs (src/zephyr/delay_zephyr.c, last_error.c,
# console/alp_console_gpio.c): every one of the flags below is fine, but
# these four are NOT, because they fire on code physically inside
# Zephyr's OWN headers (Zephyr's top-level include dir is a plain -I,
# not -isystem, so GCC does not suppress diagnostics attributed there):
#   -Wpedantic          empty structs / zero-arg variadic macros in
#                        zephyr/include/zephyr/{sys/sflist.h,
#                        sys/__assert.h,device.h}
#   -Wconversion /
#   -Wsign-conversion    narrowing/sign conversions in
#                        zephyr/include/zephyr/sys/{util.h,atomic.h},
#                        arch/common/*.h
#   -Wcast-align         Zephyr's OWN CONTAINER_OF macro
#                        (zephyr/include/zephyr/sys/util.h)
#   -Wundef              CONFIG_* Kconfig symbols Zephyr's own headers
#                        test with plain `#if CONFIG_FOO` (never
#                        `#if defined(...)`) and which autoconf.h simply
#                        omits when unset -- zephyr/include/zephyr/
#                        {rtio/sqe.h,logging/log.h} et al
#   -Wstrict-prototypes  a non-prototype function declaration in
#                        zephyr/include/zephyr/sys/cbprintf.h
# All of the above is upstream Zephyr's own code, never ours to fix
# (ADR 0017), so the required Zephyr-side profile omits them; per the
# issue's own roadmap ("Establish a required core profile first, then
# evaluate higher-noise checks such as conversion and cast alignment
# separately"), plain-CMake -- which never includes Zephyr headers --
# keeps the full 12-flag set unmodified.
if(CONFIG_ALP_SDK_STRICT_WARNINGS)
    set(_alp_sdk_warn_flags "")
    if(CMAKE_C_COMPILER_ID MATCHES "GNU" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        list(APPEND _alp_sdk_warn_flags
            -Wall -Wextra -Wformat=2 -Wshadow
            -Wmissing-prototypes -Wdouble-promotion)
    else()
        message(WARNING
            "alp-sdk: CONFIG_ALP_SDK_STRICT_WARNINGS has no flag mapping for "
            "CMAKE_C_COMPILER_ID='${CMAKE_C_COMPILER_ID}' -- building without "
            "the strict profile.")
    endif()
    if(_alp_sdk_warn_flags AND CONFIG_ALP_SDK_WERROR)
        list(APPEND _alp_sdk_warn_flags -Werror)
    endif()

    if(_alp_sdk_warn_flags)
        get_target_property(_alp_sdk_all_sources alp_sdk SOURCES)
        foreach(_alp_sdk_src IN LISTS _alp_sdk_all_sources)
            string(FIND "${_alp_sdk_src}" "${ZEPHYR_CURRENT_MODULE_DIR}/src/" _alp_sdk_pos)
            if(_alp_sdk_pos EQUAL 0)
                set_source_files_properties(${_alp_sdk_src} PROPERTIES
                    COMPILE_OPTIONS "${_alp_sdk_warn_flags}")
            endif()
        endforeach()
        unset(_alp_sdk_all_sources)
        unset(_alp_sdk_src)
        unset(_alp_sdk_pos)
    endif()
    unset(_alp_sdk_warn_flags)
endif()
