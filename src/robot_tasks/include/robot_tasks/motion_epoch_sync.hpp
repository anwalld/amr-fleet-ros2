#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rcl_interfaces/msg/parameter.hpp"
#include "rcl_interfaces/msg/parameter_type.hpp"
#include "rcl_interfaces/srv/set_parameters.hpp"
#include "rclcpp/rclcpp.hpp"

namespace robot_tasks {

// Cross-node motion_epoch & cancel_pending authority sync client.
// Enforces R1 ordering:
//   - ActivateEpoch(epoch): updates CmdVelSafetyGateNode FIRST, and only inside
//     the gate SetParameters response callback (if gate succeeded and desired_epoch_
//     still equals epoch) opens PurePursuitControllerNode with the same epoch.
//   - Seal(cancel_pending): immediately invalidates both gate (active_motion_epoch=0,
//     motion_cancel_pending=cancel_pending) and tracker (motion_epoch=0).
class MotionEpochSyncClient {
 public:
  explicit MotionEpochSyncClient(
      rclcpp::Node* node,
      std::string gate_node_name = "cmd_vel_safety_gate_node",
      std::string tracker_node_name = "pure_pursuit_controller_node")
      : node_(node) {
    if (node_ != nullptr) {
      gate_client_ = node_->create_client<rcl_interfaces::srv::SetParameters>(
          "/" + gate_node_name + "/set_parameters");
      tracker_client_ = node_->create_client<rcl_interfaces::srv::SetParameters>(
          "/" + tracker_node_name + "/set_parameters");
    }
  }

  void ActivateEpoch(const std::uint64_t epoch) {
    if (node_ == nullptr || epoch == 0U) {
      return;
    }
    desired_epoch_.store(epoch, std::memory_order_release);
    desired_cancel_pending_.store(false, std::memory_order_release);
    sync_requested_.store(true, std::memory_order_release);
    gate_synced_.store(false, std::memory_order_release);
    tracker_synced_.store(false, std::memory_order_release);
    DispatchActivate(epoch);
  }

  void Seal(const bool cancel_pending) {
    if (node_ == nullptr) {
      return;
    }
    desired_epoch_.store(0U, std::memory_order_release);
    desired_cancel_pending_.store(cancel_pending, std::memory_order_release);
    sync_requested_.store(true, std::memory_order_release);
    gate_synced_.store(false, std::memory_order_release);
    tracker_synced_.store(false, std::memory_order_release);
    DispatchSeal(cancel_pending);
  }

  void ClearCancelPending() {
    if (node_ == nullptr || desired_epoch_.load(std::memory_order_acquire) != 0U) {
      return;
    }
    desired_cancel_pending_.store(false, std::memory_order_release);
    if (!sync_requested_.load(std::memory_order_acquire)) {
      return;
    }
    if (!gate_client_ || !gate_client_->service_is_ready()) {
      gate_synced_.store(false, std::memory_order_release);
      return;
    }
    auto req = std::make_shared<rcl_interfaces::srv::SetParameters::Request>();
    req->parameters.push_back(MakeBoolParam("motion_cancel_pending", false));
    gate_client_->async_send_request(
        req, [this](rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture fut) {
          if (desired_epoch_.load(std::memory_order_acquire) == 0U &&
              !desired_cancel_pending_.load(std::memory_order_acquire) &&
              ResponseSucceeded(fut)) {
            gate_synced_.store(true, std::memory_order_release);
          }
        });
  }

  void SyncPending() {
    if (node_ == nullptr || !sync_requested_.load(std::memory_order_acquire)) {
      return;
    }
    if (gate_synced_.load(std::memory_order_acquire) &&
        tracker_synced_.load(std::memory_order_acquire)) {
      return;
    }
    const auto epoch = desired_epoch_.load(std::memory_order_acquire);
    if (epoch != 0U) {
      if (!gate_synced_.load(std::memory_order_acquire)) {
        DispatchActivate(epoch);
      } else if (!tracker_synced_.load(std::memory_order_acquire)) {
        DispatchTrackerEpoch(epoch);
      }
      return;
    }
    DispatchSeal(desired_cancel_pending_.load(std::memory_order_acquire));
  }

 private:
  static bool ResponseSucceeded(
      rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture& fut) {
    try {
      const auto resp = fut.get();
      if (!resp || resp->results.empty()) {
        return false;
      }
      for (const auto& r : resp->results) {
        if (!r.successful) {
          return false;
        }
      }
      return true;
    } catch (...) {
      return false;
    }
  }

  void DispatchActivate(const std::uint64_t epoch) {
    if (!gate_client_ || !gate_client_->service_is_ready()) {
      return;
    }
    auto req = std::make_shared<rcl_interfaces::srv::SetParameters::Request>();
    req->parameters.push_back(MakeIntParam("active_motion_epoch", static_cast<std::int64_t>(epoch)));
    req->parameters.push_back(MakeBoolParam("motion_cancel_pending", false));
    gate_client_->async_send_request(
        req, [this, epoch](rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture fut) {
          if (desired_epoch_.load(std::memory_order_acquire) != epoch) {
            return;
          }
          if (!ResponseSucceeded(fut)) {
            return;
          }
          gate_synced_.store(true, std::memory_order_release);
          DispatchTrackerEpoch(epoch);
        });
  }

  void DispatchTrackerEpoch(const std::uint64_t epoch) {
    if (!tracker_client_ || !tracker_client_->service_is_ready()) {
      return;
    }
    auto treq = std::make_shared<rcl_interfaces::srv::SetParameters::Request>();
    treq->parameters.push_back(
        MakeIntParam("motion_epoch", static_cast<std::int64_t>(epoch)));
    tracker_client_->async_send_request(
        treq, [this, epoch](rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture fut) {
          if (desired_epoch_.load(std::memory_order_acquire) == epoch && ResponseSucceeded(fut)) {
            tracker_synced_.store(true, std::memory_order_release);
          }
        });
  }

  void DispatchSeal(const bool cancel_pending) {
    if (!gate_synced_.load(std::memory_order_acquire) && gate_client_ &&
        gate_client_->service_is_ready()) {
      auto req = std::make_shared<rcl_interfaces::srv::SetParameters::Request>();
      req->parameters.push_back(MakeIntParam("active_motion_epoch", 0));
      req->parameters.push_back(MakeBoolParam("motion_cancel_pending", cancel_pending));
      gate_client_->async_send_request(
          req,
          [this, cancel_pending](
              rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture fut) {
            if (desired_epoch_.load(std::memory_order_acquire) == 0U &&
                desired_cancel_pending_.load(std::memory_order_acquire) == cancel_pending &&
                ResponseSucceeded(fut)) {
              gate_synced_.store(true, std::memory_order_release);
            }
          });
    }
    if (!tracker_synced_.load(std::memory_order_acquire) && tracker_client_ &&
        tracker_client_->service_is_ready()) {
      auto treq = std::make_shared<rcl_interfaces::srv::SetParameters::Request>();
      treq->parameters.push_back(MakeIntParam("motion_epoch", 0));
      tracker_client_->async_send_request(
          treq, [this](rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedFuture fut) {
            if (desired_epoch_.load(std::memory_order_acquire) == 0U && ResponseSucceeded(fut)) {
              tracker_synced_.store(true, std::memory_order_release);
            }
          });
    }
  }

  static rcl_interfaces::msg::Parameter MakeIntParam(const std::string& name,
                                                     const std::int64_t val) {
    rcl_interfaces::msg::Parameter p;
    p.name = name;
    p.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER;
    p.value.integer_value = val;
    return p;
  }

  static rcl_interfaces::msg::Parameter MakeBoolParam(const std::string& name, const bool val) {
    rcl_interfaces::msg::Parameter p;
    p.name = name;
    p.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL;
    p.value.bool_value = val;
    return p;
  }

  rclcpp::Node* node_ = nullptr;
  std::atomic<bool> sync_requested_{false};
  std::atomic<std::uint64_t> desired_epoch_{0U};
  std::atomic<bool> desired_cancel_pending_{false};
  std::atomic<bool> gate_synced_{false};
  std::atomic<bool> tracker_synced_{false};
  rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedPtr gate_client_;
  rclcpp::Client<rcl_interfaces::srv::SetParameters>::SharedPtr tracker_client_;
};

}  // namespace robot_tasks
