# SPDX-License-Identifier: Apache-2.0
#
# Recipe to build the alp-sdk colour-bar display example for V2N/V2M
# (<alp/display.h> only; libalp_sdk drives DRM/KMS itself).
#
# Same structure as alp-gpu2d-compose_0.6.bb.  No image recipe installs it:
# it takes over the screen, so adding it to an image is the builder's choice.
#
# The pinned SRCREV (alp-sdk-version.inc) is older than the example until the
# next release bumps it; before that, build with EXTERNALSRC from a checkout
# that carries examples/v2n/v2n-display-bars.

SUMMARY     = "ALP SDK colour-bar display example for V2N"
DESCRIPTION = "Opens display 0 through <alp/display.h> with allow_modeset, puts eight vertical colour bars on it and holds them so a person can check the panel.  See examples/v2n/v2n-display-bars/README.md."
HOMEPAGE    = "https://github.com/alplabai/alp-sdk"
LICENSE     = "Apache-2.0"
LIC_FILES_CHKSUM = "file://../../../LICENSE;md5=787726818c896f394f6627ab59d98d69"

DEPENDS = "alp-sdk"

SRC_URI = "git://github.com/alplabai/alp-sdk.git;protocol=https;branch=main"
require recipes-core/alp-sdk/alp-sdk-version.inc
# Links the per-machine libalp_sdk.so, so must not be shared across machines (#2850).
PACKAGE_ARCH = "${MACHINE_ARCH}"

S = "${WORKDIR}/git/examples/v2n/v2n-display-bars"

inherit cmake

EXTRA_OECMAKE = "-DALP_OS=yocto"

FILES:${PN} = "${bindir}/v2n-display-bars"
