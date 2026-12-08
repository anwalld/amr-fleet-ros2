#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "robot_tasks/traffic_service.hpp"

namespace robot_tasks {
namespace {
using namespace std::chrono_literals;
namespace srv = robot_interfaces_mission::srv;

class TrafficClearServiceTest : public testing::Test {
 protected:
  static void SetUpTestSuite() { rclcpp::init(0, nullptr); }
  static void TearDownTestSuite() { rclcpp::shutdown(); }

  template<class Service>
  std::shared_ptr<typename Service::Response> call(
      typename rclcpp::Client<Service>::SharedPtr client, typename Service::Request request) {
    auto future = client->async_send_request(std::make_shared<typename Service::Request>(request));
    if (executor_.spin_until_future_complete(future, 2s) != rclcpp::FutureReturnCode::SUCCESS) {
      return nullptr;
    }
    return future.get();
  }

  MissionContext context_;
  rclcpp::Node::SharedPtr server_ = std::make_shared<rclcpp::Node>("test_traffic_clear_server");
  rclcpp::Node::SharedPtr client_ = std::make_shared<rclcpp::Node>("test_traffic_clear_client");
  TrafficService traffic_{server_.get(), context_};
  rclcpp::executors::SingleThreadedExecutor executor_;

  void SetUp() override {
    executor_.add_node(server_);
    executor_.add_node(client_);
  }
};

TEST_F(TrafficClearServiceTest, ChecksPreviewBeforeReleasingAndGrantsAfterMatch) {
  auto preview = client_->create_client<srv::PreviewTrafficReservationClear>(
      "/v2/preview_traffic_reservation_clear");
  auto clear = client_->create_client<srv::ClearTrafficReservationIfMatches>(
      "/v2/clear_traffic_reservation_if_matches");
  ASSERT_TRUE(preview->wait_for_service(3s));
  ASSERT_TRUE(clear->wait_for_service(3s));

  const std::string edge = "route_edge:a__b";
  const std::string node = "route_node:b";
  ASSERT_TRUE(traffic_.ReserveRouteLocksForMission("order_a", "robot_1", {edge}, nullptr));
  ASSERT_TRUE(traffic_.ReserveRouteLocksForMission("order_b", "robot_1", {edge, node}, nullptr));
  context_.route_wait_queues[edge].push_back(RouteWaiter{"robot_2", "a", "b", 1, 1, {edge}});
  int grants = 0;
  traffic_.SetGrantCallback([&](const std::string& event, const RouteGrant& grant) {
    if (event == "granted" && grant.robot_id == "robot_2") ++grants;
  });

  srv::PreviewTrafficReservationClear::Request preview_request;
  preview_request.resource_id = edge;
  const auto impact = call<srv::PreviewTrafficReservationClear>(preview, preview_request);
  ASSERT_NE(impact, nullptr);
  ASSERT_TRUE(impact->found);
  EXPECT_EQ(impact->owner_id, "robot_1");
  EXPECT_EQ(impact->resource_ids, (std::vector<std::string>{edge, node}));
  EXPECT_TRUE(impact->resume_robot_ids.empty());

  srv::ClearTrafficReservationIfMatches::Request request;
  request.resource_id = edge;
  request.expected_owner_id = impact->owner_id;
  request.expected_resource_ids = {edge};
  auto response = call<srv::ClearTrafficReservationIfMatches>(clear, request);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->result, srv::ClearTrafficReservationIfMatches::Response::CONFLICT);
  EXPECT_EQ(context_.route_locks.size(), 2U);
  EXPECT_EQ(context_.route_locks.at(edge), "robot_1");
  EXPECT_EQ(context_.route_wait_queues.count(edge), 1U);
  EXPECT_EQ(grants, 0);

  request.expected_resource_ids = {node, edge};
  response = call<srv::ClearTrafficReservationIfMatches>(clear, request);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->result, srv::ClearTrafficReservationIfMatches::Response::SUCCESS);
  EXPECT_EQ(grants, 1);
  EXPECT_EQ(context_.route_locks.at(edge), "robot_2");
  EXPECT_EQ(context_.route_locks.count(node), 0U);
  EXPECT_TRUE(context_.route_locks_by_mission.empty());

  request.expected_owner_id.clear();
  response = call<srv::ClearTrafficReservationIfMatches>(clear, request);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->result, srv::ClearTrafficReservationIfMatches::Response::ERROR);
}

TEST_F(TrafficClearServiceTest, MatchingPreviewUnfreezesTheWholePausedGroup) {
  auto preview = client_->create_client<srv::PreviewTrafficReservationClear>(
      "/v2/preview_traffic_reservation_clear");
  auto clear = client_->create_client<srv::ClearTrafficReservationIfMatches>(
      "/v2/clear_traffic_reservation_if_matches");
  ASSERT_TRUE(preview->wait_for_service(3s));
  ASSERT_TRUE(clear->wait_for_service(3s));

  context_.station_file = TRAFFIC_CLEAR_TEST_STATIONS;
  ASSERT_TRUE(traffic_.RequestRouteSegment("robot_1", "", "a", 1).granted);
  ASSERT_TRUE(traffic_.RequestRouteSegment("robot_2", "", "b", 1).granted);
  ASSERT_TRUE(traffic_.RequestRouteSegment("robot_1", "a", "b", 1).newly_queued);
  ASSERT_TRUE(traffic_.RequestRouteSegment("robot_2", "b", "a", 1).newly_queued);
  auto is_paused = [](const auto& decision) {
    return decision.message.find("paused by deadlock fallback") != std::string::npos;
  };
  ASSERT_TRUE(is_paused(traffic_.RequestRouteSegment("robot_1", "", "a", 1)));
  ASSERT_TRUE(is_paused(traffic_.RequestRouteSegment("robot_2", "", "b", 1)));

  srv::PreviewTrafficReservationClear::Request query;
  query.resource_id = "route_node:a";
  const auto impact = call<srv::PreviewTrafficReservationClear>(preview, query);
  ASSERT_NE(impact, nullptr);
  ASSERT_TRUE(impact->found);
  EXPECT_EQ(impact->resume_robot_ids, (std::vector<std::string>{"robot_1", "robot_2"}));

  srv::ClearTrafficReservationIfMatches::Request request;
  request.resource_id = query.resource_id;
  request.expected_owner_id = impact->owner_id;
  request.expected_resource_ids = impact->resource_ids;
  request.expected_resume_robot_ids = {"robot_1"};
  const auto conflict = call<srv::ClearTrafficReservationIfMatches>(clear, request);
  ASSERT_NE(conflict, nullptr);
  EXPECT_EQ(conflict->result, srv::ClearTrafficReservationIfMatches::Response::CONFLICT);
  EXPECT_TRUE(is_paused(traffic_.RequestRouteSegment("robot_1", "", "a", 1)));
  EXPECT_TRUE(is_paused(traffic_.RequestRouteSegment("robot_2", "", "b", 1)));
  EXPECT_EQ(context_.route_locks.at(query.resource_id), "robot_1");

  request.expected_resume_robot_ids = {"robot_2", "robot_1"};
  const auto accepted = call<srv::ClearTrafficReservationIfMatches>(clear, request);
  ASSERT_NE(accepted, nullptr);
  EXPECT_EQ(accepted->result, srv::ClearTrafficReservationIfMatches::Response::SUCCESS);
  EXPECT_FALSE(is_paused(traffic_.RequestRouteSegment("robot_1", "", "a", 1)));
  EXPECT_FALSE(is_paused(traffic_.RequestRouteSegment("robot_2", "", "b", 1)));
  EXPECT_EQ(context_.route_locks.at(query.resource_id), "robot_2");
}

TEST_F(TrafficClearServiceTest, LegacyClearStillReleasesOldTaskNumber) {
  auto clear = client_->create_client<srv::ClearTrafficReservation>("/v2/clear_traffic_reservation");
  ASSERT_TRUE(clear->wait_for_service(3s));
  const std::string edge = "route_edge:a__b";
  const std::string node = "route_node:b";
  ASSERT_TRUE(traffic_.ReserveRouteLocksForMission("old_task", "", {edge, node}, nullptr));
  srv::ClearTrafficReservation::Request request;
  request.resource_id = edge;
  const auto response = call<srv::ClearTrafficReservation>(clear, request);
  ASSERT_NE(response, nullptr);
  EXPECT_TRUE(response->success);
  EXPECT_EQ(response->owner_id, "old_task");
  EXPECT_TRUE(context_.route_locks.empty());
}

class ScopedTempDir {
 public:
  ScopedTempDir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "traffic_svc_test_XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* created = mkdtemp(buf.data());
    EXPECT_NE(created, nullptr);
    if (created != nullptr) {
      path_ = created;
    }
  }
  ~ScopedTempDir() {
    if (!path_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path_, ec);
    }
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

class TrafficPersistenceServiceTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    if (!rclcpp::ok()) {
      rclcpp::init(0, nullptr);
    }
  }
  static void TearDownTestSuite() {
    if (rclcpp::ok()) {
      rclcpp::shutdown();
    }
  }

  static void InitEmptySnapshot(const std::filesystem::path& dir) {
    TrafficWalStore store(dir.string());
    TrafficWalSnapshot init;
    init.service_epoch = 1U;
    const auto res = store.Save(init);
    ASSERT_EQ(res.status, TrafficWalStatus::Persisted) << res.reason;
  }

  static std::string WriteThreeStationCatalog(const std::filesystem::path& dir) {
    const auto file = dir / "three_stations.yaml";
    std::ofstream out(file);
    out << "stations:\n"
        << "  - id: a\n    x: 0.0\n    y: 0.0\n"
        << "  - id: b\n    x: 1.0\n    y: 0.0\n"
        << "  - id: c\n    x: 2.0\n    y: 0.0\n    yield_point: true\n"
        << "routes:\n"
        << "  - from: a\n    to: b\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n"
        << "  - from: b\n    to: c\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n";
    out.close();
    return file.string();
  }

  struct Harness {
    MissionContext context;
    rclcpp::Node::SharedPtr server;
    rclcpp::Node::SharedPtr client;
    std::unique_ptr<TrafficService> traffic;
    rclcpp::executors::SingleThreadedExecutor executor;

    Harness(const std::string& persistence_dir, const std::string& station_file,
            const std::string& mode = "rolling", const bool swept_envelope_enabled = false) {
      context.station_file = station_file;
      context.traffic_reservation_mode = mode;
      rclcpp::NodeOptions opts;
      if (!persistence_dir.empty()) {
        opts.append_parameter_override("traffic_persistence_dir", persistence_dir);
      }
      if (swept_envelope_enabled) {
        opts.append_parameter_override("traffic_swept_envelope_enabled", true);
      }
      server = std::make_shared<rclcpp::Node>("test_traffic_persist_server", opts);
      client = std::make_shared<rclcpp::Node>("test_traffic_persist_client");
      traffic = std::make_unique<TrafficService>(server.get(), context);
      executor.add_node(server);
      executor.add_node(client);
    }

    template <class Service>
    std::shared_ptr<typename Service::Response> call(
        typename rclcpp::Client<Service>::SharedPtr cli, typename Service::Request request) {
      auto future = cli->async_send_request(std::make_shared<typename Service::Request>(request));
      if (executor.spin_until_future_complete(future, 2s) != rclcpp::FutureReturnCode::SUCCESS) {
        return nullptr;
      }
      return future.get();
    }
  };
};

TEST_F(TrafficPersistenceServiceTest, MissingAndCorruptSnapshotFailClosedWithoutRebuilding) {
  ScopedTempDir missing_dir;
  {
    Harness h(missing_dir.path().string(), TRAFFIC_CLEAR_TEST_STATIONS);
    EXPECT_TRUE(h.traffic->PersistenceEnabled());
    EXPECT_EQ(h.context.traffic_service_epoch, 0U);
    EXPECT_FALSE(std::filesystem::exists(missing_dir.path() / "traffic.snapshot"));
    const auto req = h.traffic->RequestRouteSegment("robot_1", "", "a", 1);
    EXPECT_FALSE(req.granted);
    EXPECT_FALSE(req.queued);
    EXPECT_NE(req.message.find("fail-closed"), std::string::npos);

    auto list_cli = h.client->create_client<srv::ListTrafficReservations>("/v2/list_traffic_reservations");
    ASSERT_TRUE(list_cli->wait_for_service(3s));
    const auto listed = h.call<srv::ListTrafficReservations>(list_cli, {});
    ASSERT_NE(listed, nullptr);
    EXPECT_FALSE(listed->success);
  }

  ScopedTempDir corrupt_dir;
  {
    std::ofstream bad(corrupt_dir.path() / "traffic.snapshot", std::ios::binary);
    bad << "CORRUPT_DATA";
    bad.close();
    Harness h(corrupt_dir.path().string(), TRAFFIC_CLEAR_TEST_STATIONS);
    EXPECT_EQ(h.context.traffic_service_epoch, 0U);
    const auto req = h.traffic->RequestRouteSegment("robot_1", "", "a", 1);
    EXPECT_FALSE(req.granted);
    EXPECT_NE(req.message.find("fail-closed"), std::string::npos);
  }
}

TEST_F(TrafficPersistenceServiceTest, RestartProtectsUnreconciledLocksFromRenewTransferReleaseAndClear) {
  ScopedTempDir dir;
  InitEmptySnapshot(dir.path());
  const std::string catalog = WriteThreeStationCatalog(dir.path());
  std::uint64_t epoch_first = 0U;
  std::uint64_t rev_a = 0U;

  {
    Harness h(dir.path().string(), catalog);
    ASSERT_GT(h.context.traffic_service_epoch, 1U);
    epoch_first = h.context.traffic_service_epoch;
    const auto granted = h.traffic->RequestRouteSegment("robot_1", "", "a", 1);
    ASSERT_TRUE(granted.granted);
    ASSERT_EQ(granted.resource_revisions.size(), 1U);
    rev_a = granted.resource_revisions.front();
  }

  {
    Harness h(dir.path().string(), catalog);
    ASSERT_GT(h.context.traffic_service_epoch, epoch_first);
    ASSERT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");
    ASSERT_EQ(h.context.route_lock_revisions.at("route_node:a"), rev_a);

    // Same owner cannot renew unreconciled resource.
    const auto same_owner = h.traffic->RequestRouteSegment("robot_1", "", "a", 1);
    EXPECT_FALSE(same_owner.granted);
    EXPECT_FALSE(same_owner.queued);

    // Other owner is blocked from taking over unreconciled resource.
    const auto other_owner = h.traffic->RequestRouteSegment("robot_2", "", "a", 1);
    EXPECT_FALSE(other_owner.granted);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");

    // External release service refuses unreconciled resource (even with valid epoch/rev or batch empty).
    auto rel_cli = h.client->create_client<srv::ReleaseRouteSegment>("/v2/release_route_segment");
    ASSERT_TRUE(rel_cli->wait_for_service(3s));
    srv::ReleaseRouteSegment::Request rel_req;
    rel_req.robot_id = "robot_1";
    rel_req.resource_ids = {"route_node:a"};
    rel_req.expected_service_epoch = h.context.traffic_service_epoch;
    rel_req.expected_revisions = {rev_a};
    const auto rel_resp = h.call<srv::ReleaseRouteSegment>(rel_cli, rel_req);
    ASSERT_NE(rel_resp, nullptr);
    EXPECT_FALSE(rel_resp->success);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");

    // Internal release and mission cleanup also refuse to remove unreconciled resource.
    const auto internal_rel = h.traffic->ReleaseRouteSegment("robot_1", {});
    EXPECT_TRUE(internal_rel.release_gate_denied);
    EXPECT_TRUE(internal_rel.released_resource_ids.empty());
    h.traffic->ReleaseRouteLocksForMission("robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");

    // Same owner acquires a fresh resource 'c'; clearing 'c' touches robot_1's unreconciled 'a' -> reject whole batch.
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "c", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_3", "", "c", 1).newly_queued);
    int grant_events = 0;
    h.traffic->SetGrantCallback([&](const std::string& event, const RouteGrant&) {
      if (event == "granted") ++grant_events;
    });

    auto clear_cli = h.client->create_client<srv::ClearTrafficReservation>("/v2/clear_traffic_reservation");
    ASSERT_TRUE(clear_cli->wait_for_service(3s));
    srv::ClearTrafficReservation::Request legacy_req;
    legacy_req.resource_id = "route_node:c";
    const auto legacy_resp = h.call<srv::ClearTrafficReservation>(clear_cli, legacy_req);
    ASSERT_NE(legacy_resp, nullptr);
    EXPECT_FALSE(legacy_resp->success);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
    EXPECT_EQ(grant_events, 0);

    auto prev_cli = h.client->create_client<srv::PreviewTrafficReservationClear>(
        "/v2/preview_traffic_reservation_clear");
    auto cond_cli = h.client->create_client<srv::ClearTrafficReservationIfMatches>(
        "/v2/clear_traffic_reservation_if_matches");
    ASSERT_TRUE(prev_cli->wait_for_service(3s));
    ASSERT_TRUE(cond_cli->wait_for_service(3s));
    srv::PreviewTrafficReservationClear::Request prev_req;
    prev_req.resource_id = "route_node:c";
    const auto preview = h.call<srv::PreviewTrafficReservationClear>(prev_cli, prev_req);
    ASSERT_NE(preview, nullptr);
    ASSERT_TRUE(preview->found);

    srv::ClearTrafficReservationIfMatches::Request cond_req;
    cond_req.resource_id = "route_node:c";
    cond_req.expected_owner_id = preview->owner_id;
    cond_req.expected_resource_ids = preview->resource_ids;
    cond_req.expected_resume_robot_ids = preview->resume_robot_ids;
    const auto cond_resp = h.call<srv::ClearTrafficReservationIfMatches>(cond_cli, cond_req);
    ASSERT_NE(cond_resp, nullptr);
    EXPECT_EQ(cond_resp->result, srv::ClearTrafficReservationIfMatches::Response::ERROR);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
    EXPECT_EQ(grant_events, 0);
  }
}

TEST_F(TrafficPersistenceServiceTest, RuntimeWriteFailureLatchesAndReleaseGrantPersistsAcrossRestart) {
  ScopedTempDir dir;
  InitEmptySnapshot(dir.path());
  const std::string catalog = WriteThreeStationCatalog(dir.path());

  {
    Harness h(dir.path().string(), catalog);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "a", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).newly_queued);
    int grants = 0;
    h.traffic->SetGrantCallback([&](const std::string& event, const RouteGrant& grant) {
      if (event == "granted" && grant.robot_id == "robot_2") ++grants;
    });
    const auto released = h.traffic->ReleaseRouteSegment("robot_1", {"route_node:a"});
    EXPECT_FALSE(released.invalid_expected);
    EXPECT_EQ(grants, 1);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_2");
  }

  // Verify release-triggered grant survived restart.
  {
    Harness h(dir.path().string(), catalog);
    ASSERT_EQ(h.context.route_locks.at("route_node:a"), "robot_2");

    // Inject runtime .new directory blocker -> Update fails, no grant event, stays latched even after removal.
    const auto blocker = dir.path() / "traffic.snapshot.new";
    ASSERT_TRUE(std::filesystem::create_directory(blocker));
    int grants = 0;
    h.traffic->SetGrantCallback([&](const std::string& event, const RouteGrant&) {
      if (event == "granted") ++grants;
    });
    const auto failed = h.traffic->RequestRouteSegment("robot_3", "", "c", 1);
    EXPECT_FALSE(failed.granted);
    EXPECT_EQ(grants, 0);
    EXPECT_EQ(h.context.route_locks.count("route_node:c"), 0U);

    std::filesystem::remove(blocker);
    const auto still_latched = h.traffic->RequestRouteSegment("robot_3", "", "c", 1);
    EXPECT_FALSE(still_latched.granted);
    EXPECT_NE(still_latched.message.find("fail-closed"), std::string::npos);
  }
}

TEST_F(TrafficPersistenceServiceTest, RollingBackoffPreallocatesFullPathPersistsAndProtectsBatchRelease) {
  ScopedTempDir dir;
  const std::string catalog = WriteThreeStationCatalog(dir.path());

  // 1) Persistence mode: rolling deadlock with escape station 'c' atomically preallocates b__c + c,
  // persists to WAL, blocks third robot, and protects active backoff resources from batch release.
  {
    InitEmptySnapshot(dir.path());
    Harness h(dir.path().string(), catalog, "rolling");
    std::vector<std::string> actions;
    auto sub = h.client->create_subscription<robot_interfaces_mission::msg::TrafficYield>(
        "/traffic/yield", rclcpp::QoS(20).reliable(),
        [&](const robot_interfaces_mission::msg::TrafficYield::SharedPtr msg) {
          actions.push_back(msg->action);
        });
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "b", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "b", "a", 1).newly_queued);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "a", "b", 1).newly_queued);
    for (int i = 0; i < 10 && actions.empty(); ++i) {
      h.executor.spin_some(20ms);
    }
    ASSERT_FALSE(actions.empty());
    EXPECT_EQ(actions.front(), "backoff");
    EXPECT_EQ(h.context.route_locks.at("route_edge:b__c"), "robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");

    // Third robot competing for backoff segment b->c is queued.
    const auto r3 = h.traffic->RequestRouteSegment("robot_3", "b", "c", 1);
    EXPECT_FALSE(r3.granted);
    EXPECT_TRUE(r3.queued);

    // Batch arrival cleanup (empty resource_ids) does NOT release active backoff resources.
    const auto batch = h.traffic->ReleaseRouteSegment("robot_1", {});
    EXPECT_TRUE(batch.release_gate_denied);
    EXPECT_EQ(h.context.route_locks.at("route_edge:b__c"), "robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");

    // Explicit segment release of passed resource b__c succeeds while preserving destination c.
    const auto explicit_rel = h.traffic->ReleaseRouteSegment("robot_1", {"route_edge:b__c"});
    EXPECT_FALSE(explicit_rel.release_gate_denied);
    EXPECT_EQ(h.context.route_locks.count("route_edge:b__c"), 0U);
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
  }

  // 2) Verify persisted backoff destination survives restart as unreconciled lock.
  {
    Harness h(dir.path().string(), catalog, "rolling");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
  }

  // 3) WAL failure during rolling backoff aborts without partial commit or publishing backoff.
  ScopedTempDir fail_dir;
  InitEmptySnapshot(fail_dir.path());
  {
    Harness h(fail_dir.path().string(), catalog, "rolling");
    std::vector<std::string> actions;
    auto sub = h.client->create_subscription<robot_interfaces_mission::msg::TrafficYield>(
        "/traffic/yield", rclcpp::QoS(20).reliable(),
        [&](const robot_interfaces_mission::msg::TrafficYield::SharedPtr msg) {
          actions.push_back(msg->action);
        });
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "b", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).granted);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "b", "a", 1).newly_queued);
    // Block WAL write before triggering the cycle!
    const auto blocker = fail_dir.path() / "traffic.snapshot.new";
    ASSERT_TRUE(std::filesystem::create_directory(blocker));
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "a", "b", 1).newly_queued);
    for (int i = 0; i < 10; ++i) {
      h.executor.spin_some(20ms);
    }
    EXPECT_TRUE(actions.empty());
    EXPECT_EQ(h.context.route_locks.count("route_edge:b__c"), 0U);
    EXPECT_EQ(h.context.route_locks.count("route_node:c"), 0U);
    EXPECT_TRUE(FindRouteWaiter("robot_1", h.context.route_wait_queues).has_value());
    std::filesystem::remove(blocker);
  }
}

TEST_F(TrafficPersistenceServiceTest, MultiHopBackoffPreservesFutureSegmentsAndRetainsOnCancelDisconnect) {
  ScopedTempDir dir;
  const auto four_stations = dir.path() / "four_stations.yaml";
  {
    std::ofstream out(four_stations);
    out << "stations:\n"
        << "  - id: a\n    x: 0.0\n    y: 0.0\n"
        << "  - id: b\n    x: 1.0\n    y: 0.0\n"
        << "  - id: c\n    x: 2.0\n    y: 0.0\n"
        << "  - id: d\n    x: 3.0\n    y: 0.0\n    yield_point: true\n"
        << "routes:\n"
        << "  - from: a\n    to: b\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n"
        << "  - from: b\n    to: c\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n"
        << "  - from: c\n    to: d\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n";
  }

  Harness h("", four_stations.string(), "rolling");
  std::vector<robot_interfaces_mission::msg::TrafficYield> yields;
  auto sub = h.client->create_subscription<robot_interfaces_mission::msg::TrafficYield>(
      "/traffic/yield", rclcpp::QoS(20).reliable(),
      [&](const robot_interfaces_mission::msg::TrafficYield::SharedPtr msg) {
        yields.push_back(*msg);
      });
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "b", 1).granted);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).granted);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "b", "a", 1).newly_queued);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "a", "b", 1).newly_queued);
  for (int i = 0; i < 10 && yields.empty(); ++i) {
    h.executor.spin_some(20ms);
  }
  ASSERT_FALSE(yields.empty());
  EXPECT_EQ(yields.front().action, "backoff");
  EXPECT_EQ(yields.front().station_path, (std::vector<std::string>{"b", "c", "d"}));
  // Full 2-hop path preallocated: b__c, c, c__d, d.
  EXPECT_EQ(h.context.route_locks.at("route_edge:b__c"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_edge:c__d"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:d"), "robot_1");

  // Segment-by-segment request for b->c grants only b__c + c while keeping c__d + d reserved.
  const auto seg1 = h.traffic->RequestRouteSegment("robot_1", "b", "c", 1);
  EXPECT_TRUE(seg1.granted);
  EXPECT_EQ(seg1.resource_ids, (std::vector<std::string>{"route_edge:b__c", "route_node:c"}));

  // Arrive at c: explicit release of passed b__c + b frees them while keeping c__d and d!
  const auto rel1 = h.traffic->ReleaseRouteSegment("robot_1", {"route_node:b", "route_edge:b__c"});
  EXPECT_FALSE(rel1.release_gate_denied);
  EXPECT_EQ(h.context.route_locks.count("route_edge:b__c"), 0U);
  EXPECT_EQ(h.context.route_locks.at("route_edge:c__d"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:d"), "robot_1");

  // Cancel / disconnect (WithdrawRouteWaits + batch release attempt) retains unverified c__d + d.
  h.traffic->WithdrawRouteWaits("robot_1");
  const auto batch_on_cancel = h.traffic->ReleaseRouteSegment("robot_1", {});
  EXPECT_TRUE(batch_on_cancel.release_gate_denied);
  EXPECT_EQ(h.context.route_locks.at("route_edge:c__d"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:d"), "robot_1");
}

TEST_F(TrafficPersistenceServiceTest, TransientBlockedBackoffDoesNotFalsePauseAndResolvesWhenCleared) {
  ScopedTempDir dir;
  const auto four_stations = dir.path() / "four_stations_transient.yaml";
  {
    std::ofstream out(four_stations);
    out << "stations:\n"
        << "  - id: a\n    x: 0.0\n    y: 0.0\n"
        << "  - id: b\n    x: 1.0\n    y: 0.0\n"
        << "  - id: c\n    x: 2.0\n    y: 0.0\n"
        << "  - id: d\n    x: 3.0\n    y: 0.0\n    yield_point: true\n"
        << "routes:\n"
        << "  - from: a\n    to: b\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n"
        << "  - from: b\n    to: c\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n"
        << "  - from: c\n    to: d\n    distance_m: 1.0\n    bidirectional: true\n    enabled: true\n";
  }

  Harness h("", four_stations.string(), "rolling");
  std::vector<std::string> actions;
  auto sub = h.client->create_subscription<robot_interfaces_mission::msg::TrafficYield>(
      "/traffic/yield", rclcpp::QoS(20).reliable(),
      [&](const robot_interfaces_mission::msg::TrafficYield::SharedPtr msg) {
        actions.push_back(msg->action);
      });

  // robot_3 temporarily occupies intermediate station c on robot_1's only backoff path b->c->d.
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "b", 1).granted);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).granted);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_3", "", "c", 1).granted);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "b", "a", 1).newly_queued);
  ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "a", "b", 1).newly_queued);

  // Spin past 3+ seconds (multiple 1Hz deadlock checks): MUST NOT emit false "pause"!
  const auto t_start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t_start < 2500ms) {
    h.executor.spin_some(50ms);
  }
  for (const auto& act : actions) {
    EXPECT_NE(act, "pause");
  }
  EXPECT_EQ(h.context.route_locks.count("route_node:d"), 0U);

  // Now robot_3 vacates c -> next 1Hz tick must preallocate b->c->d and emit "backoff"!
  ASSERT_FALSE(h.traffic->ReleaseRouteSegment("robot_3", {"route_node:c"}).release_gate_denied);
  const auto t_rel = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t_rel < 2500ms &&
         std::find(actions.begin(), actions.end(), "backoff") == actions.end()) {
    h.executor.spin_some(50ms);
  }
  EXPECT_NE(std::find(actions.begin(), actions.end(), "backoff"), actions.end());
  EXPECT_EQ(h.context.route_locks.at("route_edge:b__c"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_edge:c__d"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:d"), "robot_1");
}

TEST_F(TrafficPersistenceServiceTest, WholeRouteRollbackPreservesPriorLocksHighWaterMarkAndLatchesOnWalFailure) {
  ScopedTempDir dir;
  InitEmptySnapshot(dir.path());
  const std::string catalog = WriteThreeStationCatalog(dir.path());

  {
    Harness h(dir.path().string(), catalog, "whole_route");
    // Pre-existing lock for robot_1 without a mission index entry.
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "a", 1).granted);
    const auto prior_rev = h.context.route_lock_revisions.at("route_node:a");

    const TrafficLockState saved = static_cast<const TrafficLockState&>(h.context);
    ASSERT_TRUE(h.traffic->ReserveRouteLocksForMission(
        "order_1", "robot_1", {"route_node:a", "route_edge:a__b", "route_node:b"}, nullptr));
    const auto high_water = h.context.next_route_lock_revision;
    ASSERT_GT(high_water, prior_rev);

    // Rollback succeeds: keeps prior lock 'a', removes newly added 'a__b' & 'b', never rewinds revision high-water.
    std::string err;
    ASSERT_TRUE(h.traffic->RollbackMissionRouteReservation(saved, &err)) << err;
    EXPECT_EQ(h.context.route_locks.size(), 1U);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");
    EXPECT_EQ(h.context.route_lock_revisions.at("route_node:a"), prior_rev);
    EXPECT_TRUE(h.context.route_locks_by_mission.empty());
    EXPECT_GE(h.context.next_route_lock_revision, high_water);

    // Reserve again, then inject secondary WAL failure on rollback -> retains reservation and latches fail-closed.
    const TrafficLockState saved2 = static_cast<const TrafficLockState&>(h.context);
    ASSERT_TRUE(h.traffic->ReserveRouteLocksForMission(
        "order_2", "robot_1", {"route_node:a", "route_edge:a__b", "route_node:b"}, nullptr));
    const auto blocker = dir.path() / "traffic.snapshot.new";
    ASSERT_TRUE(std::filesystem::create_directory(blocker));
    err.clear();
    EXPECT_FALSE(h.traffic->RollbackMissionRouteReservation(saved2, &err));
    EXPECT_FALSE(err.empty());
    EXPECT_EQ(h.context.route_locks.count("route_edge:a__b"), 1U);
    EXPECT_EQ(h.context.route_locks.count("route_node:b"), 1U);
    std::filesystem::remove(blocker);
    EXPECT_FALSE(h.traffic->RequestRouteSegment("robot_2", "", "c", 1).granted);
  }
}

TEST_F(TrafficPersistenceServiceTest, V3ClearEnforcesEpochRevisionReplayGuardsAndAtomicGrant) {
  ScopedTempDir dir;
  InitEmptySnapshot(dir.path());
  const std::string catalog = WriteThreeStationCatalog(dir.path());

  // Boot 1: robot_1 holds route_node:a.
  {
    Harness h(dir.path().string(), catalog);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "a", 1).granted);
  }

  srv::PreviewTrafficReservationClearV3::Response stale_boot2_preview;
  // Boot 2: route_node:a is unreconciled; test stale preview, same-owner re-acquire revision drift,
  // and capture a preview from boot 2 to replay on boot 3.
  {
    Harness h(dir.path().string(), catalog);
    auto prev_v3 = h.client->create_client<srv::PreviewTrafficReservationClearV3>(
        "/v3/preview_traffic_reservation_clear");
    auto clear_v3 = h.client->create_client<srv::ClearTrafficReservationIfMatchesV3>(
        "/v3/clear_traffic_reservation_if_matches");
    ASSERT_TRUE(prev_v3->wait_for_service(3s));
    ASSERT_TRUE(clear_v3->wait_for_service(3s));

    srv::PreviewTrafficReservationClearV3::Request pq;
    pq.resource_id = "route_node:a";
    const auto p1 = h.call<srv::PreviewTrafficReservationClearV3>(prev_v3, pq);
    ASSERT_NE(p1, nullptr);
    ASSERT_TRUE(p1->found);
    EXPECT_EQ(p1->service_epoch, h.context.traffic_service_epoch);
    EXPECT_EQ(p1->owner_id, "robot_1");
    EXPECT_EQ(p1->resource_ids, (std::vector<std::string>{"route_node:a"}));
    ASSERT_EQ(p1->resource_revisions.size(), 1U);
    EXPECT_EQ(p1->unreconciled_resource_ids, (std::vector<std::string>{"route_node:a"}));
    stale_boot2_preview = *p1;

    // Missing verification_reason -> ERROR.
    srv::ClearTrafficReservationIfMatchesV3::Request bad_req;
    bad_req.resource_id = "route_node:a";
    bad_req.expected_service_epoch = p1->service_epoch;
    bad_req.expected_owner_id = p1->owner_id;
    bad_req.expected_resource_ids = p1->resource_ids;
    bad_req.expected_resource_revisions = p1->resource_revisions;
    bad_req.expected_resume_robot_ids = p1->resume_robot_ids;
    bad_req.operator_id = "op_1";
    bad_req.verification_reason = "";
    const auto bad_resp = h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, bad_req);
    ASSERT_NE(bad_resp, nullptr);
    EXPECT_EQ(bad_resp->result, srv::ClearTrafficReservationIfMatchesV3::Response::ERROR);

    // Stale preview: robot_1 acquires route_node:c -> old preview p1 fails with CONFLICT.
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "c", 1).granted);
    bad_req.verification_reason = "field checked clear";
    const auto stale_resp = h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, bad_req);
    ASSERT_NE(stale_resp, nullptr);
    EXPECT_EQ(stale_resp->result, srv::ClearTrafficReservationIfMatchesV3::Response::CONFLICT);

    // Take fresh preview p2 containing {route_node:a, route_node:c}.
    const auto p2 = h.call<srv::PreviewTrafficReservationClearV3>(prev_v3, pq);
    ASSERT_NE(p2, nullptr);
    ASSERT_TRUE(p2->found);
    ASSERT_EQ(p2->resource_ids.size(), 2U);

    // Same owner releases route_node:c and re-acquires route_node:c -> same resource set, higher revision!
    const auto rel_c = h.traffic->ReleaseRouteSegment("robot_1", {"route_node:c"});
    ASSERT_FALSE(rel_c.invalid_expected);
    ASSERT_FALSE(rel_c.release_gate_denied);
    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_1", "", "c", 1).granted);

    srv::ClearTrafficReservationIfMatchesV3::Request reacquire_req;
    reacquire_req.resource_id = "route_node:a";
    reacquire_req.expected_service_epoch = p2->service_epoch;
    reacquire_req.expected_owner_id = p2->owner_id;
    reacquire_req.expected_resource_ids = p2->resource_ids;
    reacquire_req.expected_resource_revisions = p2->resource_revisions;
    reacquire_req.expected_resume_robot_ids = p2->resume_robot_ids;
    reacquire_req.operator_id = "op_1";
    reacquire_req.verification_reason = "field checked clear";
    const auto rev_conflict =
        h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, reacquire_req);
    ASSERT_NE(rev_conflict, nullptr);
    EXPECT_EQ(rev_conflict->result, srv::ClearTrafficReservationIfMatchesV3::Response::CONFLICT);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_1");
    EXPECT_EQ(h.context.route_locks.at("route_node:c"), "robot_1");

    // Release route_node:c cleanly before boot 3 so boot 3 only has route_node:a unreconciled.
    ASSERT_FALSE(h.traffic->ReleaseRouteSegment("robot_1", {"route_node:c"}).release_gate_denied);
  }

  // Boot 3: replay of boot 2 preview fails with CONFLICT (service_epoch changed);
  // fresh preview succeeds, advances revision, clears unreconciled lock, grants waiter atomically.
  {
    Harness h(dir.path().string(), catalog);
    auto prev_v3 = h.client->create_client<srv::PreviewTrafficReservationClearV3>(
        "/v3/preview_traffic_reservation_clear");
    auto clear_v3 = h.client->create_client<srv::ClearTrafficReservationIfMatchesV3>(
        "/v3/clear_traffic_reservation_if_matches");
    ASSERT_TRUE(prev_v3->wait_for_service(3s));
    ASSERT_TRUE(clear_v3->wait_for_service(3s));

    ASSERT_TRUE(h.traffic->RequestRouteSegment("robot_2", "", "a", 1).newly_queued);
    int grants_to_r2 = 0;
    h.traffic->SetGrantCallback([&](const std::string& event, const RouteGrant& grant) {
      if (event == "granted" && grant.robot_id == "robot_2") ++grants_to_r2;
    });

    // Replay boot 2 preview -> CONFLICT.
    srv::ClearTrafficReservationIfMatchesV3::Request replay_req;
    replay_req.resource_id = "route_node:a";
    replay_req.expected_service_epoch = stale_boot2_preview.service_epoch;
    replay_req.expected_owner_id = stale_boot2_preview.owner_id;
    replay_req.expected_resource_ids = stale_boot2_preview.resource_ids;
    replay_req.expected_resource_revisions = stale_boot2_preview.resource_revisions;
    replay_req.expected_resume_robot_ids = stale_boot2_preview.resume_robot_ids;
    replay_req.operator_id = "op_1";
    replay_req.verification_reason = "replay attempt";
    const auto replay_resp =
        h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, replay_req);
    ASSERT_NE(replay_resp, nullptr);
    EXPECT_EQ(replay_resp->result, srv::ClearTrafficReservationIfMatchesV3::Response::CONFLICT);
    EXPECT_EQ(grants_to_r2, 0);

    // Fresh preview on boot 3 -> matches and grants robot_2 in same transaction.
    srv::PreviewTrafficReservationClearV3::Request pq;
    pq.resource_id = "route_node:a";
    const auto p3 = h.call<srv::PreviewTrafficReservationClearV3>(prev_v3, pq);
    ASSERT_NE(p3, nullptr);
    ASSERT_TRUE(p3->found);
    ASSERT_GT(p3->service_epoch, stale_boot2_preview.service_epoch);

    const auto rev_before = h.context.next_route_lock_revision;
    srv::ClearTrafficReservationIfMatchesV3::Request ok_req;
    ok_req.resource_id = "route_node:a";
    ok_req.expected_service_epoch = p3->service_epoch;
    ok_req.expected_owner_id = p3->owner_id;
    ok_req.expected_resource_ids = p3->resource_ids;
    ok_req.expected_resource_revisions = p3->resource_revisions;
    ok_req.expected_resume_robot_ids = p3->resume_robot_ids;
    ok_req.operator_id = "op_1";
    ok_req.verification_reason = "visually verified robot_1 removed from station a";
    const auto ok_resp = h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, ok_req);
    ASSERT_NE(ok_resp, nullptr);
    EXPECT_EQ(ok_resp->result, srv::ClearTrafficReservationIfMatchesV3::Response::SUCCESS);
    EXPECT_GT(h.context.next_route_lock_revision, rev_before);
    EXPECT_EQ(grants_to_r2, 1);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_2");
  }

  // Boot 4: verify robot_2 grant persisted across restart, and WAL failure on /v3 clear latches fail-closed.
  {
    Harness h(dir.path().string(), catalog);
    ASSERT_EQ(h.context.route_locks.at("route_node:a"), "robot_2");
    auto prev_v3 = h.client->create_client<srv::PreviewTrafficReservationClearV3>(
        "/v3/preview_traffic_reservation_clear");
    auto clear_v3 = h.client->create_client<srv::ClearTrafficReservationIfMatchesV3>(
        "/v3/clear_traffic_reservation_if_matches");
    ASSERT_TRUE(prev_v3->wait_for_service(3s));
    ASSERT_TRUE(clear_v3->wait_for_service(3s));

    srv::PreviewTrafficReservationClearV3::Request pq;
    pq.resource_id = "route_node:a";
    const auto p4 = h.call<srv::PreviewTrafficReservationClearV3>(prev_v3, pq);
    ASSERT_NE(p4, nullptr);
    ASSERT_TRUE(p4->found);

    const auto blocker = dir.path() / "traffic.snapshot.new";
    ASSERT_TRUE(std::filesystem::create_directory(blocker));
    srv::ClearTrafficReservationIfMatchesV3::Request fail_req;
    fail_req.resource_id = "route_node:a";
    fail_req.expected_service_epoch = p4->service_epoch;
    fail_req.expected_owner_id = p4->owner_id;
    fail_req.expected_resource_ids = p4->resource_ids;
    fail_req.expected_resource_revisions = p4->resource_revisions;
    fail_req.expected_resume_robot_ids = p4->resume_robot_ids;
    fail_req.operator_id = "op_1";
    fail_req.verification_reason = "wal failure injection";
    const auto fail_resp = h.call<srv::ClearTrafficReservationIfMatchesV3>(clear_v3, fail_req);
    ASSERT_NE(fail_resp, nullptr);
    EXPECT_EQ(fail_resp->result, srv::ClearTrafficReservationIfMatchesV3::Response::ERROR);
    EXPECT_EQ(h.context.route_locks.at("route_node:a"), "robot_2");
    std::filesystem::remove(blocker);
    // Remains latched fail-closed.
    EXPECT_FALSE(h.traffic->RequestRouteSegment("robot_3", "", "c", 1).granted);
  }
}

TEST_F(TrafficPersistenceServiceTest, ReleaseRouteSegmentServiceEnforcesSweptEnvelopeClearanceAndFreshness) {
  ScopedTempDir dir;
  const std::string catalog = WriteThreeStationCatalog(dir.path());
  Harness h("", catalog, "rolling");
  auto release_srv = h.client->create_client<srv::ReleaseRouteSegment>("/v2/release_route_segment");
  ASSERT_TRUE(release_srv->wait_for_service(3s));

  const auto r1_seg = h.traffic->RequestRouteSegment("robot_1", "a", "b", 1);
  ASSERT_TRUE(r1_seg.granted);
  ASSERT_EQ(r1_seg.resource_ids, (std::vector<std::string>{"route_edge:a__b", "route_node:b"}));
  const auto r2_wait = h.traffic->RequestRouteSegment("robot_2", "a", "b", 1);
  ASSERT_TRUE(r2_wait.newly_queued);

  h.traffic->SetConflictPolygons(ConflictPolygonMap{{
      "route_edge:a__b",
      ConflictPolygon{{0.0, 0.0}, {2.0, 0.0}, {2.0, 2.0}, {0.0, 2.0}},
  }});
  h.traffic->SetEnvelopeMaxPoseAgeSeconds(0.5);

  srv::ReleaseRouteSegment::Request req;
  req.robot_id = "robot_1";
  req.resource_ids = r1_seg.resource_ids;
  req.expected_service_epoch = h.context.traffic_service_epoch;
  req.expected_revisions = r1_seg.resource_revisions;

  // 1) 车尾未出界 -> /v2/release_route_segment 拒绝释放并保留锁，robot_2 不获授。
  RobotEnvelopeSample sample;
  sample.footprint = InflatedFootprint{{
      {1.85, 0.4}, {2.65, 0.4}, {2.65, 1.2}, {1.85, 1.2},
  }};
  sample.stamp_s = h.traffic->NowSeconds();
  sample.clock_valid = true;
  h.traffic->UpdateRobotEnvelopeSample("robot_1", sample);

  const auto overhang_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(overhang_resp, nullptr);
  EXPECT_FALSE(overhang_resp->success);
  EXPECT_TRUE(overhang_resp->released_resource_ids.empty());
  EXPECT_TRUE(overhang_resp->granted_robot_ids.empty());
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:b"), "robot_1");

  // 2) 足迹已离开冲突区但位姿过期 -> 仍拒绝释放并保留锁。
  sample.footprint = InflatedFootprint{{
      {2.15, 0.4}, {2.95, 0.4}, {2.95, 1.2}, {2.15, 1.2},
  }};
  sample.stamp_s = h.traffic->NowSeconds() - 2.0;
  h.traffic->UpdateRobotEnvelopeSample("robot_1", sample);

  const auto stale_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(stale_resp, nullptr);
  EXPECT_FALSE(stale_resp->success);
  EXPECT_TRUE(stale_resp->released_resource_ids.empty());
  EXPECT_TRUE(stale_resp->granted_robot_ids.empty());
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_1");
  EXPECT_EQ(h.context.route_locks.at("route_node:b"), "robot_1");

  // 3) 完全清出且位姿新鲜 -> 成功释放并原子补授等待车 robot_2。
  sample.stamp_s = h.traffic->NowSeconds();
  h.traffic->UpdateRobotEnvelopeSample("robot_1", sample);

  const auto clear_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(clear_resp, nullptr);
  EXPECT_TRUE(clear_resp->success);
  EXPECT_EQ(clear_resp->released_resource_ids, r1_seg.resource_ids);
  EXPECT_EQ(clear_resp->granted_robot_ids, (std::vector<std::string>{"robot_2"}));
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_2");
  EXPECT_EQ(h.context.route_locks.at("route_node:b"), "robot_2");
}

TEST_F(TrafficPersistenceServiceTest, SweptEnvelopeEnabledLoadsCatalogPolygonsAndGatesRelease) {
  ScopedTempDir dir;
  const std::string catalog = WriteThreeStationCatalog(dir.path());
  Harness h("", catalog, "rolling", /*swept_envelope_enabled=*/true);
  auto release_srv = h.client->create_client<srv::ReleaseRouteSegment>("/v2/release_route_segment");
  ASSERT_TRUE(release_srv->wait_for_service(3s));

  const auto r1_seg = h.traffic->RequestRouteSegment("robot_1", "a", "b", 1);
  ASSERT_TRUE(r1_seg.granted);
  ASSERT_EQ(r1_seg.resource_ids, (std::vector<std::string>{"route_edge:a__b", "route_node:b"}));
  const auto r2_wait = h.traffic->RequestRouteSegment("robot_2", "a", "b", 1);
  ASSERT_TRUE(r2_wait.newly_queued);

  srv::ReleaseRouteSegment::Request req;
  req.robot_id = "robot_1";
  req.resource_ids = r1_seg.resource_ids;
  req.expected_service_epoch = h.context.traffic_service_epoch;
  req.expected_revisions = r1_seg.resource_revisions;

  // 1) No pose sample yet -> release denied by catalog-loaded conflict polygons.
  const auto no_pose_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(no_pose_resp, nullptr);
  EXPECT_FALSE(no_pose_resp->success);
  EXPECT_TRUE(no_pose_resp->released_resource_ids.empty());
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_1");

  // 2) Robot center past station b (1.0, 0.0) at x=1.55 with yaw=0, rear_extent=0.45 -> rear at 1.10
  //    still overlaps route_node:b box [0.55, 1.45] -> release denied.
  RobotEnvelopeSample sample;
  sample.footprint = TrafficService::BuildInflatedFootprint(1.55, 0.0, 0.0, 0.30, 0.25, 0.10, 0.05);
  sample.stamp_s = h.traffic->NowSeconds();
  sample.clock_valid = true;
  h.traffic->UpdateRobotEnvelopeSample("robot_1", sample);

  const auto overhang_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(overhang_resp, nullptr);
  EXPECT_FALSE(overhang_resp->success);
  EXPECT_TRUE(overhang_resp->released_resource_ids.empty());
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_1");

  // 3) Robot well clear at x=2.20 (rear at 1.75 > 1.45) with fresh stamp -> release succeeds and grants robot_2.
  sample.footprint = TrafficService::BuildInflatedFootprint(2.20, 0.0, 0.0, 0.30, 0.25, 0.10, 0.05);
  sample.stamp_s = h.traffic->NowSeconds();
  h.traffic->UpdateRobotEnvelopeSample("robot_1", sample);

  const auto clear_resp = h.call<srv::ReleaseRouteSegment>(release_srv, req);
  ASSERT_NE(clear_resp, nullptr);
  EXPECT_TRUE(clear_resp->success);
  EXPECT_EQ(clear_resp->released_resource_ids, r1_seg.resource_ids);
  EXPECT_EQ(clear_resp->granted_robot_ids, (std::vector<std::string>{"robot_2"}));
  EXPECT_EQ(h.context.route_locks.at("route_edge:a__b"), "robot_2");
  EXPECT_EQ(h.context.route_locks.at("route_node:b"), "robot_2");
}
}  // namespace
}  // namespace robot_tasks
