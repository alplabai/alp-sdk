# SPDX-License-Identifier: Apache-2.0
#
# Build config for the ROS 2 Jazzy subset the Alp images ship (the alp-ros
# feature group: rclcpp + the message/transport stack + alp-perception).
# Required by conf/distro/alp.conf so every DISTRO=alp build gets it -- this is
# recipe-intent, NOT a CI scratch local.conf.
#
# Two things meta-ros's full recipe set needs that we deliberately do without:
#
#  1. cmake_qt5 (meta-qt5) -- pulled by the GUI/sim/visualization recipes
#     (gazebo, rviz, rqt, moveit, mapviz, ...). meta-qt5 is not vendored and
#     none of those recipes are in any alp image, so mask them; otherwise a
#     plain .bbappend that inherits the missing class is a hard parse error.
#  2. rmw-connextdds -> rti-connext-dds (proprietary, not in the OSS pkg).
#     rmw-implementation hard-lists every RMW backend; drop Connext so it
#     builds against the open backends (Fast-DDS stays the default RMW).
#
# Copyright (C) 2026 Alp Lab AB

# --- 1. mask the cmake_qt5-inheriting recipes (version-agnostic regexes) ----
BBMASK += "/meta-ros-common/recipes-devtools/gazebo-classic/gazebo11_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo-classic/sdformat9_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-gui8_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/gz-gui8/gz-gui8_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-gui9_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-launch7_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-launch8_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-sim8_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/gz-sim9_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/ignition-gazebo6_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/ignition-gui6_"
BBMASK += "/meta-ros-common/recipes-devtools/gazebo/ignition-launch5_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/cartographer-ros/cartographer-rviz_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/find-object-2d/find-object-2d_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/fuse/fuse-viz_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/gz-sim-vendor/gz-sim-vendor_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/imu-tools/rviz-imu-plugin_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/mapviz/mapviz-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/mapviz/mapviz_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/mapviz/multires-image_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/mapviz/tile-map_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit-visual-tools/moveit-visual-tools_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-ros-visualization_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-app-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-assistant_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-controllers_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-core-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-framework_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/moveit/moveit-setup-srdf-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/navigation2/nav2-rviz-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/octomap-rviz-plugins/octomap-rviz-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/plotjuggler-ros/plotjuggler-ros_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/plotjuggler/plotjuggler_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/polygon-ros/polygon-rviz-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/qt-gui-core/qt-gui-cpp_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rmf-task/rmf-task_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rmf-visualization/rmf-visualization-rviz2-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/ros-gz/ros-gz-sim_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/ros-image-to-qimage/ros-image-to-qimage_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rqt-image-overlay/rqt-image-overlay_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rqt-image-view/rqt-image-view_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rqt/rqt-gui-cpp_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz-2d-overlay-plugins/rviz-2d-overlay-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz-visual-tools/rviz-visual-tools_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz/rviz-common_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz/rviz-default-plugins_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz/rviz-rendering_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/rviz/rviz2_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/snowbot-operating-system/snowbot-operating-system_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/stomp/stomp_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/swri-console/swri-console_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/turtlesim/turtlesim_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/vision-msgs-layers/vision-msgs-layers_"
BBMASK += "/meta-ros2-jazzy/recipes-bbappends/vision-msgs/vision-msgs-rviz-plugins_"

# --- 2. drop the proprietary Connext RMW backend ---------------------------
DEPENDS:remove:pn-rmw-implementation = "rmw-connextdds"
