# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_sdk_chips_test LANGUAGES C)

# da9292_internal.h (chips/da9292/) is deliberately NOT installed / not
# part of <alp/chips/da9292.h>'s public surface -- it exists only so
# test_power.c can directly exercise da9292_poll_budget_step(), the
# #757 poll-budget boundary logic the I2C test double's address-keyed
# (not per-register) canned-response model can't reach end-to-end.
#
# bme280_internal.h (chips/bme280/) is the same pattern -- it exists
# only so test_sensors.c can directly exercise bme280_unpack_h4_h5(),
# the #797 H4/H5 shared-nibble unpack the disabled i2c-emul fake can't
# reach (see the fake-fixtures note below).
#
# bmp581_verdict.h (examples/aen/aen-evk-demo/src/) is the pure BMP581
# health-verdict logic pulled out of that example's main.c (#2035) so
# test_sensors.c can exercise it here -- main.c itself only builds
# against the real E1M-AEN801 board target.
#
# cc3501e_link_verdict.h (examples/aen/aen-evk-demo/src/) is the same
# example's GET_VERSION link verdict, pulled out for the same reason
# (#2035) so test_cc3501e.c can exercise it here.
#
# sound_verdict.h (examples/aen/aen-evk-demo/src/) is the same example's
# Phase 11 sound-out/PDM-in energy-correlation verdict, pulled out for the
# same reason (#2037) so test_sound_verdict.c can exercise it here.
#
# ioexp_verdict.h (examples/aen/aen-evk-demo/src/) is the same example's
# Phase 4 I/O-expander polarity round-trip verdict, pulled out for the
# same reason (#2098 review follow-up) so test_ioexp_verdict.c can
# exercise it here.
#
# amp_fault_verdict.h (examples/aen/aen-evk-demo/src/) is the same
# example's Phase 11 AMP_FAULT raw-pin mapping, pulled out for the same
# reason (#2097 review follow-up) so test_audio.c can exercise it here.
#
# riftrunner_logic.h (examples/aen/aen-tilt-arcade/src/) is that game's tilt,
# movement and score-bar arithmetic (#3241), pure functions so
# test_riftrunner_logic.c can check them without a panel or a sensor.
#
# range_policy.h (examples/v2n/v2n-power-monitor/src/) is that example's
# INA228 auto-range decision, a pure function kept in a header so
# test_ina228.c can exercise it here without the Linux-only example main.c.
#
# hw_rev_verdict.h (examples/aen/aen-evk-demo/src/) is the same example's
# Phase 11 r1/r2 IO8-safety gate, pulled out for the same reason (#2138) so
# test_hw_rev_verdict.c can exercise it here against
# alp_hw_info_classify_manifest() (hw_info_manifest.h, already reachable
# app-wide via zephyr/CMakeLists.txt's zephyr_include_directories(src/common)
# -- the same internal header tests/zephyr/hw_info/src/main.c uses).
target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../chips/da9292
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../chips/bme280
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../examples/aen/aen-evk-demo/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../examples/aen/aen-tilt-arcade/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../examples/v2n/v2n-power-monitor/src)

target_sources(app PRIVATE
    src/main.c
    src/test_accelerators.c
    src/test_audio.c
    src/test_blocks.c
    src/test_cameras.c
    src/test_cc3501e.c
    src/test_connectivity.c
    src/test_core_surfaces.c
    src/test_displays.c
    src/test_gd32_bridge.c
    src/test_industrial.c
    src/test_industrial_drivers.c
    src/test_platform_ics.c
    src/test_rv3028c7_wake.c
    src/test_ina228.c
    src/test_power.c
    src/test_security.c
    src/test_sensors.c
    src/test_sound_verdict.c
    src/test_ioexp_verdict.c
    src/test_hw_rev_verdict.c
    src/test_riftrunner_logic.c
)

# Fake i2c-emul fixtures (fake_lsm6dso / fake_ssd1306 / fake_bme280)
# are compiled out by maintainer decision (commit 4b0b33d5): driver
# register-protocol validation happens on real silicon via
# examples/v2n/v2n-brd-i2c-bringup, not against these doubles (see
# CHANGELOG.md, "Removed -- chips: fake-based register tests"). The
# fake-using ZTESTs stay in tree but are gated on
# DT_NODE_EXISTS(DT_NODELABEL(fake_lsm6dso)) so they compile to
# no-ops while the fake_* nodes below stay commented out.
#
# target_sources(app PRIVATE
#     src/fake_lsm6dso.c
#     src/fake_ssd1306.c
#     src/fake_bme280.c
# )

# Fake i2c-emul fixtures for the 2026-09 chip-driver session's new
# register-protocol coverage -- these stay ACTIVE (their overlay DT
# nodes are NOT commented out): there is no real-silicon substitute
# test for rv3028c7 / tcal9538 / icm42670 / bmi323 / bmp581 / ina236 /
# tas2563 yet, unlike the three chips retired above, and the act8760 /
# da9292 / tps628640 fakes guard the PMIC write paths (a wrong write
# there can drop a live rail).  Do not fold these into the dormant
# block above -- see each fake_*.c file header for the
# protocol it models.
target_sources(app PRIVATE
    src/fake_rv3028c7.c
    src/fake_tcal9538.c
    src/fake_icm42670.c
    src/fake_bmi323.c
    src/fake_bmp581.c
    src/fake_ina236.c
    src/fake_ina228.c
    src/fake_optiga.c
    src/fake_tas2563.c
    src/fake_gd32bridge.c
    src/fake_act8760.c
    src/fake_da9292.c
    src/fake_tps628640.c
)

# test_industrial_drivers.c intercepts the GPIO/PWM/SPI calls the motor and
# thermocouple drivers make so it can assert their order and values.
zephyr_link_libraries(
    -Wl,--wrap=alp_gpio_write
    -Wl,--wrap=alp_pwm_set_duty
    -Wl,--wrap=alp_spi_transceive)
