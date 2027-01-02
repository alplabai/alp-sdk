// Copyright 2026 Alp Lab AB
// SPDX-License-Identifier: Apache-2.0
//
// alp_perception
// ==============
//
// ROS 2 perception node for V2N + V2N-M1.  On V2N-M1 the on-module
// DEEPX DX-M1 NPU runs the object detection from a .dxnn model.  V2N
// has no DX-M1 and refuses a .dxnn; there the on-die DRP-AI3 runs it
// from a model that you compile for DRP-AI.  Either way the ROS 2 message contract is the same, so customer downstream
// nodes (navigation, planning, etc.) don't care which SoM is below.
//
//
// ── Topology ───────────────────────────────────────────────────
//
//   ┌─────────────────────────────────────────────────────────┐
//   │              alp_perception (this node)                  │
//   │                                                          │
//   │   ┌──────────┐ ┌──────────┐ ┌──────────────────┐         │
//   │   │ sensors  │ │ camera   │ │ DEEPX / DRP-AI   │         │
//   │   │ (ICM42670│ │ capture  │ │ object detector  │         │
//   │   │ +INA236  │ │ pipeline │ │ (cnn yolov*-style)│         │
//   │   │ 3V3 rail)│ │          │ │                  │         │
//   │   └─────┬────┘ └─────┬────┘ └────────┬─────────┘         │
//   │         │            │               │                   │
//   │         ▼            ▼               ▼                   │
//   │   /alp/imu        /alp/image    /alp/detections           │
//   │   /alp/rail_3v3  (sensor_msgs)  (vision_msgs/             │
//   │   (sensor_msgs)                   Detection2DArray)       │
//   └─────────────────────────────────────────────────────────┘
//
//                              ▲
//                              │  /alp/cmd_vel
//                              │  (geometry_msgs/Twist)
//                              │
//                       customer planning node
//
//
// ── How V2N vs V2N-M1 differs ──────────────────────────────────
//
// Both SKUs run the same ROS 2 graph.  The difference is the NPU, and
// with it the model the image must carry.  On Linux
// alp_inference_open(backend=AUTO) picks the backend from the model
// format, not from the SKU:
//
//   - ALP_INFERENCE_MODEL_DRPAI -> ALP_INFERENCE_BACKEND_DRPAI
//       (V2N and V2M: both have the DRP-AI3)
//   - ALP_INFERENCE_MODEL_DXNN  -> ALP_INFERENCE_BACKEND_DEEPX_DXM1
//       (V2M only)
//
// A model is never converted from one format to the other.  The config in
// deepx_dispatch.cpp names the DXNN format and ships without a model:
// add a .dxnn for V2M, or a DRP-AI model and its format for V2N.  Until
// then the open fails and the detections stay empty.
//
// The SoM preset's `capabilities:` block drives which backends the
// A55/Yocto build compiles in -- both engines are Linux-side only
// (DRP-AI3 via the MERA runtime, DX-M1 via libdxrt over PCIe): the
// orchestrator emits -DALP_SDK_USE_DRPAI_V2N=ON on every V2N-family
// SKU and additionally -DALP_SDK_USE_DEEPX_DXM1=ON on V2M101..V2M106
// (`deepx_dxm1: true`).  On V2N101 (no DEEPX silicon) the DEEPX
// body isn't compiled in, so a DXNN model is refused there with
// ALP_ERR_NOSUPPORT.  The M33/Zephyr slice carries neither engine --
// see issues #58/#59.
// Customer board.yaml does NOT pin a backend -- silicon is the
// source of truth.

#include <chrono>
#include <memory>
#include <string>

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/battery_state.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <vision_msgs/msg/detection2_d_array.hpp>
#include <geometry_msgs/msg/twist.hpp>

#include "alp/peripheral.h"
#include "alp/inference.h"

#include "sensor_pubs.hpp"
#include "deepx_dispatch.hpp"

using namespace std::chrono_literals;

namespace alp
{

/// Main ROS 2 node combining the sensor publishers + the object-
/// detection dispatcher.  All ROS traffic is asynchronous; sensor
/// reads happen on a 50 Hz timer + the inference loop runs on its
/// own thread (managed by DeepxDispatcher).
class PerceptionNode : public rclcpp::Node
{
  public:
	PerceptionNode() : Node("alp_perception")
	{
		RCLCPP_INFO(get_logger(), "alp_perception starting up on V2N family");

		// Open the inference backend (AUTO -- the SDK picks the NPU
		// from the model format).  The dispatcher publishes detections
		// on /alp/detections.
		dispatcher_ = std::make_unique<DeepxDispatcher>(*this);

		// Bring up the sensor publishers (IMU + 3V3 rail monitor).
		// sensor_pubs.cpp owns the alp_i2c_t handles + the 50 Hz
		// sample timer.
		sensors_ = std::make_unique<SensorPublishers>(*this);

		// Subscribe to /alp/cmd_vel so customer planning nodes can
		// hand us motion commands.  We don't drive motors directly
		// from here (that's the drone-autopilot demo's job); this
		// subscription proves the bidirectional ROS contract.
		cmd_sub_ = create_subscription<geometry_msgs::msg::Twist>(
		    "/alp/cmd_vel", 10, [this](geometry_msgs::msg::Twist::SharedPtr msg) {
			    RCLCPP_DEBUG(get_logger(),
			                 "cmd_vel: linear=%.2f angular=%.2f",
			                 msg->linear.x,
			                 msg->angular.z);
		    });

		// Watchdog: log node-up + the resolved inference backend.
		watchdog_ = create_wall_timer(5s, [this] {
			RCLCPP_INFO(get_logger(), "alive -- inference backend %s", dispatcher_->backend_name());
		});
	}

  private:
	std::unique_ptr<DeepxDispatcher>                           dispatcher_;
	std::unique_ptr<SensorPublishers>                          sensors_;
	rclcpp::Subscription<geometry_msgs::msg::Twist>::SharedPtr cmd_sub_;
	rclcpp::TimerBase::SharedPtr                               watchdog_;
};

} // namespace alp

int main(int argc, char **argv)
{
	rclcpp::init(argc, argv);
	rclcpp::spin(std::make_shared<alp::PerceptionNode>());
	rclcpp::shutdown();
	return 0;
}
