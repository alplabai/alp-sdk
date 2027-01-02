# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_sdk_ble_gatt_server_test LANGUAGES C)

target_sources(app PRIVATE src/main.c src/late_answer.c)

# late_answer.c plays the Bluetooth host and a slow peer.  k_sem_give() is
# passed through; the wrapper only holds one callback right before it signals.
zephyr_ld_options(
    -Wl,--wrap=bt_conn_le_create
    -Wl,--wrap=bt_gatt_read
    -Wl,--wrap=bt_gatt_write
    -Wl,--wrap=z_impl_k_sem_give)
