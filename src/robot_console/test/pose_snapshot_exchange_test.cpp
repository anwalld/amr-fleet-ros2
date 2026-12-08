#include <gtest/gtest.h>

#include "robot_console/ros_bridge.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QGraphicsLineItem>
#include <QGraphicsPolygonItem>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <chrono>
#include <thread>

#include "robot_console_core/main_window.hpp"
#include "robot_console_core/map_scene.hpp"
#include "robot_console_core/smoke_run.hpp"

namespace robot_console {
namespace {

using namespace std::chrono_literals;
using Snapshot = robot_interfaces_business::srv::GetOperatorSnapshot;
using Stations = robot_interfaces_mission::srv::ListStations;
using Routes = robot_interfaces_mission::srv::ListStationRoutes;
using Odometry = nav_msgs::msg::Odometry;
using Traffic = robot_interfaces_mission::msg::TrafficState;
using Event = std_msgs::msg::String;

constexpr int kRobotCount = 6;
const QString kBlockOwner = QStringLiteral("traffic_block:maintenance");

std::string robotId(int index) { return "robot_" + std::to_string(index + 1); }

class PoseSnapshotExchangeTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    static int argc = 1;
    static char name[] = "pose_snapshot_exchange_test";
    static char* argv[] = {name, nullptr};
    app_ = std::make_unique<QApplication>(argc, argv);
    rclcpp::InitOptions options;
    options.set_domain_id(218);
    rclcpp::init(0, nullptr, options);
    registerMetaTypes();
  }

  static void TearDownTestSuite() {
    rclcpp::shutdown();
    app_.reset();
  }

  void SetUp() override {
    executor_.add_node(fixture_);
    for (int i = 0; i < kRobotCount; ++i) {
      odom_[i] = fixture_->create_publisher<Odometry>("/" + robotId(i) + "/odom", rclcpp::SensorDataQoS());
    }
    traffic_ = fixture_->create_publisher<Traffic>("/traffic/state", rclcpp::QoS(10).reliable());
    events_ = fixture_->create_publisher<Event>("/fleet/agent_events", rclcpp::QoS(10).reliable());
    snapshot_ = fixture_->create_service<Snapshot>(
        "/v2/get_operator_snapshot", [](Snapshot::Request::SharedPtr, Snapshot::Response::SharedPtr response) {
          response->success = true;
          for (int i = 0; i < kRobotCount; ++i) response->fleet_robot_ids.push_back(robotId(i));
        });
    stations_ = fixture_->create_service<Stations>(
        "/v2/list_stations", [](Stations::Request::SharedPtr, Stations::Response::SharedPtr response) {
          response->success = true;
          response->station_ids = {"a", "b"};
          response->x = {0.0, 1.0};
          response->y = {0.0, 0.0};
        });
    routes_ = fixture_->create_service<Routes>(
        "/v2/list_station_routes", [](Routes::Request::SharedPtr, Routes::Response::SharedPtr response) {
          response->success = true;
          response->from_station = {"a"};
          response->to_station = {"b"};
        });
    QObject::connect(&bridge_, &RosBridge::poseSnapshotAvailable, &observer_,
                     [this] { ++wakes_sent_; }, Qt::DirectConnection);
    QObject::connect(&bridge_, &RosBridge::poseSnapshotAvailable, &observer_,
                     [this] { ++wakes_delivered_; }, Qt::QueuedConnection);
    QObject::connect(&bridge_, &DataSource::poseReceived, &observer_,
                     [this] { ++legacy_poses_; }, Qt::QueuedConnection);
    QObject::connect(&bridge_, &DataSource::trafficReceived, &observer_, [this](const TrafficStateData& traffic) {
      transactions_.push_back(traffic.owner_ids.value(0));
    }, Qt::QueuedConnection);
    QObject::connect(&bridge_, &DataSource::eventReceived, &observer_, [this](const FleetEvent& event) {
      transactions_.push_back(event.data.value(QStringLiteral("state")).toString());
    }, Qt::QueuedConnection);
    QObject::connect(&bridge_, &DataSource::trafficReceived, &observer_,
                     [this] { ++traffic_callbacks_; }, Qt::DirectConnection);
    QObject::connect(&bridge_, &DataSource::eventReceived, &observer_,
                     [this] { ++event_callbacks_; }, Qt::DirectConnection);
  }

  void TearDown() override { bridge_.stop(); }

  // 推进 ROS 服务及发现，故意不处理 Qt 队列或定时器。
  template <typename Predicate>
  bool waitForRos(Predicate ready, std::chrono::milliseconds timeout = 8000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      executor_.spin_some();
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  }

  bool publishPoseRound(int round) {
    for (int i = 0; i < kRobotCount; ++i) {
      Odometry msg;
      msg.header.stamp.sec = round;
      msg.header.stamp.nanosec = 250000000;
      msg.pose.pose.position.x = round * 100 + i;
      msg.pose.pose.position.y = round * 0.5 + i;
      msg.pose.pose.orientation.z = 1.0;
      msg.pose.pose.orientation.w = 0.0;
      msg.twist.twist.linear.x = round * 0.125;
      msg.twist.twist.angular.z = -(i + 1) * 0.25;
      odom_[i]->publish(msg);
    }
    return waitForRos([&] {
      const auto latest = bridge_.latestPoseSnapshot();
      if (latest->size() != kRobotCount) return false;
      for (auto it = latest->cbegin(); it != latest->cend(); ++it) {
        if (it->received < static_cast<quint64>(round)) return false;
      }
      return true;
    }, 2000ms);
  }

  void expectDrawnRound(MapScene& scene, int round) {
    const auto stamps = scene.takePaintedStamps();
    ASSERT_EQ(stamps.size(), kRobotCount);
    for (int i = 0; i < kRobotCount; ++i) {
      const QString robot = QString::fromStdString(robotId(i));
      const auto* item = scene.robotItem(robot);
      ASSERT_NE(item, nullptr);
      EXPECT_EQ(item->pos(), MapScene::toScene(round * 100 + i, round * 0.5 + i));
      EXPECT_DOUBLE_EQ(item->rotation(), -180.0);
      EXPECT_DOUBLE_EQ(stamps.value(robot), round + 0.25);
    }
  }

  static std::unique_ptr<QApplication> app_;
  rclcpp::Node::SharedPtr fixture_ = std::make_shared<rclcpp::Node>("pose_snapshot_fixture");
  rclcpp::executors::SingleThreadedExecutor executor_;
  std::array<rclcpp::Publisher<Odometry>::SharedPtr, kRobotCount> odom_;
  rclcpp::Publisher<Traffic>::SharedPtr traffic_;
  rclcpp::Publisher<Event>::SharedPtr events_;
  rclcpp::Service<Snapshot>::SharedPtr snapshot_;
  rclcpp::Service<Stations>::SharedPtr stations_;
  rclcpp::Service<Routes>::SharedPtr routes_;
  QObject observer_;
  std::atomic<int> wakes_sent_{0};
  std::atomic<int> traffic_callbacks_{0};
  std::atomic<int> event_callbacks_{0};
  int wakes_delivered_ = 0;
  int legacy_poses_ = 0;
  QStringList transactions_;
  RosBridge bridge_;
};

std::unique_ptr<QApplication> PoseSnapshotExchangeTest::app_;

TEST_F(PoseSnapshotExchangeTest, SlowFrameKeepsLatestFleetAndOrderedTransactions) {
  constexpr int kLastRound = 15;
  MainWindow window(&bridge_);
  auto& scene = *window.mapScene();
  QTemporaryDir out;
  ASSERT_TRUE(out.isValid());
  SmokeRun smoke(&bridge_, nullptr, 0.1, 15.0, out.filePath(QStringLiteral("smoke.tsv")));
  int smoke_exit = -1;
  QObject::connect(&smoke, &SmokeRun::done, &smoke, [&](int code) { smoke_exit = code; });
  smoke.start();
  bridge_.start();
  ASSERT_TRUE(waitForRos([&] {
    for (const auto& pub : odom_) {
      if (pub->get_subscription_count() != 1) return false;
    }
    return traffic_->get_subscription_count() == 1 && events_->get_subscription_count() == 1;
  }));
  const auto publishers = fixture_->get_node_graph_interface()->get_publisher_names_and_types_by_node(
      "robot_console", "/");
  for (const auto& publisher : publishers) {
    EXPECT_TRUE(publisher.first == "/rosout" || publisher.first == "/parameter_events") << publisher.first;
  }

  ASSERT_TRUE(publishPoseRound(1));
  ASSERT_TRUE(waitForRos([&] { return wakes_sent_ > 0; }));
  const auto before = bridge_.latestPoseSnapshot();
  ASSERT_TRUE(waitForRos([&] {
    QCoreApplication::sendPostedEvents(&smoke, QEvent::MetaCall);
    return smoke.measuring();
  }));
  scene.flushPending();
  expectDrawnRound(scene, 1);

  for (int round = 2; round <= 12; ++round) ASSERT_TRUE(publishPoseRound(round)) << round;
  const auto latest = bridge_.latestPose(QStringLiteral("robot_6"));
  ASSERT_TRUE(latest.has_value());
  EXPECT_DOUBLE_EQ(latest->x, 1205.0);
  EXPECT_DOUBLE_EQ(latest->y, 11.0);
  EXPECT_NEAR(latest->yaw, std::acos(-1.0), 1e-12);
  EXPECT_DOUBLE_EQ(latest->vx, 1.5);
  EXPECT_DOUBLE_EQ(latest->wz, -1.5);
  EXPECT_DOUBLE_EQ(latest->stamp, 12.25);
  EXPECT_EQ(latest->robot, QStringLiteral("robot_6"));
  EXPECT_FALSE(bridge_.latestPose(QStringLiteral("unknown")).has_value());

  // 等前一条 ROS 回调完成后发下一条，建立跨话题的实际入站顺序。
  Traffic traffic;
  traffic.resource_ids = {"route_edge:a__b"};
  traffic.owner_ids = {"robot_1"};
  traffic_->publish(traffic);
  ASSERT_TRUE(waitForRos([&] { return traffic_callbacks_ == 1; }));
  Event event;
  event.data = R"({"state":"block_requested"})";
  events_->publish(event);
  ASSERT_TRUE(waitForRos([&] { return event_callbacks_ == 1; }));
  traffic.owner_ids = {kBlockOwner.toStdString()};
  traffic_->publish(traffic);
  ASSERT_TRUE(waitForRos([&] { return traffic_callbacks_ == 2; }));
  event.data = R"({"state":"block_applied"})";
  events_->publish(event);
  ASSERT_TRUE(waitForRos([&] { return event_callbacks_ == 2; }));

  EXPECT_EQ(wakes_sent_.load(), 1);
  EXPECT_EQ(wakes_delivered_, 0);
  EXPECT_TRUE(transactions_.isEmpty());
  EXPECT_EQ(scene.robotItem(QStringLiteral("robot_6"))->pos(), MapScene::toScene(105.0, 5.5));
  scene.flushPending();
  expectDrawnRound(scene, 12);
  ASSERT_TRUE(publishPoseRound(13));

  QCoreApplication::sendPostedEvents(&bridge_, QEvent::MetaCall);
  QCoreApplication::sendPostedEvents(&observer_, QEvent::MetaCall);
  EXPECT_EQ(wakes_delivered_, 1);
  ASSERT_TRUE(publishPoseRound(14));
  EXPECT_EQ(wakes_sent_.load(), 1);
  EXPECT_EQ(transactions_, (QStringList{QStringLiteral("robot_1"), QStringLiteral("block_requested"),
                                        kBlockOwner, QStringLiteral("block_applied")}));
  QCoreApplication::sendPostedEvents(&scene, QEvent::MetaCall);
  const auto* edge = scene.edge(QStringLiteral("a"), QStringLiteral("b"));
  ASSERT_NE(edge, nullptr);
  EXPECT_EQ(edge->line->pen().color(), MapScene::blockColor());

  scene.flushPending();
  expectDrawnRound(scene, 14);
  ASSERT_TRUE(publishPoseRound(kLastRound));
  ASSERT_TRUE(waitForRos([&] { return wakes_sent_ >= 2; }));
  scene.flushPending();
  expectDrawnRound(scene, kLastRound);
  QCoreApplication::sendPostedEvents(&bridge_, QEvent::MetaCall);
  QCoreApplication::sendPostedEvents(&observer_, QEvent::MetaCall);
  scene.flushPending();
  EXPECT_TRUE(scene.takePaintedStamps().isEmpty());
  EXPECT_EQ(wakes_sent_.load(), 2);
  EXPECT_EQ(wakes_delivered_, 2);
  EXPECT_EQ(legacy_poses_, 0);

  const auto end = bridge_.latestPoseSnapshot();
  constexpr int kSmokeTimeoutMs = 5000;
  QElapsedTimer smoke_wait;
  smoke_wait.start();
  while (smoke_exit == -1 && smoke_wait.elapsed() < kSmokeTimeoutMs) {
    QTest::qWait(20);
  }
  ASSERT_NE(smoke_exit, -1) << "Timed out waiting for SmokeRun::done after " << kSmokeTimeoutMs << " ms";
  ASSERT_EQ(smoke_exit, 0);
  for (int i = 0; i < kRobotCount; ++i) {
    const QString robot = QString::fromStdString(robotId(i));
    ASSERT_EQ(before->value(robot).received, 1u);
    EXPECT_DOUBLE_EQ(before->value(robot).pose.stamp, 1.25);
    EXPECT_EQ(end->value(robot).received, static_cast<quint64>(kLastRound));
    EXPECT_EQ(smoke.metrics().poseCount(robot), end->value(robot).received - before->value(robot).received);
  }
  EXPECT_EQ(smoke.metrics().robotsWithPose(), kRobotCount);
}

}  // namespace
}  // namespace robot_console
