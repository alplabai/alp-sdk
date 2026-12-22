# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_sdk_usb_test LANGUAGES C)

target_sources(app PRIVATE src/main.c)
# usbh_device.h, to read what the virtual host enumerated.
target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/usb/host)
