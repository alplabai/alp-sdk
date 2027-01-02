# SPDX-License-Identifier: Apache-2.0
#
# Builds the ROS 2 alp_perception node from
# alp-sdk/examples/v2n/v2n-m1-ros-perception/ and installs it
# under /opt/ros/jazzy/share/alp_perception/.

inherit ros_distro_jazzy
inherit ros_superflore_generated

# Build type: ament_cmake.  meta-ros names the build-type class
# ros_<ROS_BUILD_TYPE> (e.g. ros_ament_cmake), matching the idiom the
# generated recipes use -- there is no bare `ament_cmake` class.
ROS_BUILD_TYPE = "ament_cmake"
inherit ros_${ROS_BUILD_TYPE}

SUMMARY = "Alp SDK ROS 2 perception node for V2N + V2N-M1"
DESCRIPTION = "Publishes IMU / GNSS / battery / camera / \
               object-detection topics from the Alp SDK chip \
               drivers.  Inference on the DEEPX DX-M1 (V2N-M1, \
               .dxnn model) or the DRP-AI3 (model compiled for \
               DRP-AI).  Same source for both."
HOMEPAGE = "https://github.com/alplabai/alp-sdk"
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://../../../LICENSE;md5=787726818c896f394f6627ab59d98d69"

# SRCREV (the release-tag commit) comes from alp-sdk-version.inc.
SRC_URI = "git://github.com/alplabai/alp-sdk.git;protocol=https;branch=main"
require recipes-core/alp-sdk/alp-sdk-version.inc
# Links the per-machine libalp_sdk.so, so must not be shared across machines (#2850).
PACKAGE_ARCH = "${MACHINE_ARCH}"

# Sub-path within the alp-sdk repo where the ROS package lives.
S = "${WORKDIR}/git/examples/v2n/v2n-m1-ros-perception"

ROS_BUILD_DEPENDS = " \
    ament-cmake     \
    rclcpp          \
    std-msgs        \
    sensor-msgs     \
    vision-msgs     \
    geometry-msgs   \
    image-transport \
    cv-bridge       \
"

ROS_EXPORT_DEPENDS = "${ROS_BUILD_DEPENDS}"
ROS_BUILDTOOL_DEPENDS = "ament-cmake-native"
ROS_BUILDTOOL_EXPORT_DEPENDS = ""
ROS_EXEC_DEPENDS = "${ROS_BUILD_DEPENDS}"

DEPENDS = "${ROS_BUILD_DEPENDS} ${ROS_BUILDTOOL_DEPENDS} alp-sdk alp-chips"
RDEPENDS:${PN} = "${ROS_EXEC_DEPENDS} alp-sdk"

# The DEEPX DX-M1 runtime (dx-driver/dx-rt) is NOT a dependency of this
# node.  It is a SoM/machine-level install: the three V2M machine confs
# add dx-driver/dx-rt only on the V2M variants (which carry DEEPX
# silicon), via conf/machine/include/e1m-v2m-deepx.inc when
# ALP_ENABLE_DEEPX_DXM1 = "1" (on by default whenever DEEPX's
# meta-deepx-m1 layer is in bblayers.conf).  On V2N101/V2N102 (no DEEPX)
# alp_inference_open() refuses a .dxnn model (ALP_ERR_NOSUPPORT, no
# fallback to DRP-AI): the node needs a model compiled for DRP-AI there.
# Same source builds for both; the machine's install set and the model
# differ.
