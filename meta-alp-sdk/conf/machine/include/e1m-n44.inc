# SPDX-License-Identifier: Apache-2.0
#
# R9A09G056N44GBG (RZ/V2N N44) tune, shared by E1M-V2N101..103 and
# E1M-V2M101..103.  The N44 A55 has no Arm crypto extension (datasheet
# R01DS0466EJ0130 Table 1.3-1; no aes/sha1/sha2/pmull in /proc/cpuinfo on an
# E1M-V2M103), but poky's tune-cortexa55 hard-codes "aarch64 crypto cortexa55",
# i.e. -mcpu=cortex-a55+crypto and the armv8-2a-crypto package arch (#3120).
# This tune keeps the Cortex-A55 scheduling and drops +crypto.
#
# N44 packages therefore carry package arch "cortexa55-nocrypto" and never
# share a feed or sstate with the N48 machines (stock "cortexa55" tune).
AVAILTUNES += "cortexa55-nocrypto"
ARMPKGARCH:tune-cortexa55-nocrypto         = "cortexa55-nocrypto"
TUNE_FEATURES:tune-cortexa55-nocrypto      = "aarch64 cortexa55"
PACKAGE_EXTRA_ARCHS:tune-cortexa55-nocrypto = "${PACKAGE_EXTRA_ARCHS:tune-armv8-2a} cortexa55-nocrypto"
BASE_LIB:tune-cortexa55-nocrypto           = "lib64"
DEFAULTTUNE = "cortexa55-nocrypto"
