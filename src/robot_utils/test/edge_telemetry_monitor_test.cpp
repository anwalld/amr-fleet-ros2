#include "robot_utils/edge_telemetry_reader.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

class TempDir {
 public:
  TempDir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "edge_tele_test_XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* dir = ::mkdtemp(buf.data());
    EXPECT_NE(dir, nullptr);
    if (dir != nullptr) {
      path_ = dir;
    }
  }
  ~TempDir() {
    if (!path_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path_, ec);
    }
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

lm_edge_telemetry_shm MakeValidPage(
    const std::uint32_t seq, const std::uint64_t sample_ns, const std::uint32_t runq_p99_us,
    const std::uint32_t rtt_us, const std::uint32_t retrans_ppm,
    const std::string& nic_name = "eth0") {
  lm_edge_telemetry_shm page{};
  page.magic = LM_TELEMETRY_MAGIC;
  page.abi_version = LM_TELEMETRY_ABI_VERSION;
  page.size_bytes = LM_TELEMETRY_SIZE_BYTES;
  page.seq = seq;
  page.valid_mask = LM_TELEMETRY_VALID_RUNQLAT | LM_TELEMETRY_VALID_NIC(0);
  page.writer_instance_id = 42U;
  page.runq_sample_mono_ns = sample_ns;
  page.runq_window_count = 10U;
  page.runq_p50_us = runq_p99_us / 2U;
  page.runq_p99_us = runq_p99_us;
  char name_buf[16]{};
  std::strncpy(name_buf, nic_name.c_str(), sizeof(name_buf) - 1U);
  std::memcpy(page.nics[0].ifname_words, name_buf, sizeof(name_buf));
  page.nics[0].sample_mono_ns = sample_ns;
  page.nics[0].window_count = 10U;
  page.nics[0].valid_mask = LM_TELEMETRY_NIC_VALID_RTT | LM_TELEMETRY_NIC_VALID_RETRANS;
  page.nics[0].rtt_us = rtt_us;
  page.nics[0].retrans_ppm = retrans_ppm;
  return page;
}

void WritePageToFile(const std::filesystem::path& file, const lm_edge_telemetry_shm& page) {
  const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(::write(fd, &page, sizeof(page)), static_cast<ssize_t>(sizeof(page)));
  ::close(fd);
}

TEST(EdgeTelemetryMonitorTest, RejectsTruncatedMappingAndRecoversOnSameInode) {
  TempDir dir;
  const auto file = dir.path() / "edge.shm";
  WritePageToFile(file, MakeValidPage(2U, 1000U, 800U, 500U, 0U));
  robot_utils::EdgeTelemetryReader reader(file.string());
  ASSERT_EQ(reader.Read().status, robot_utils::EdgeTelemetryReadStatus::kOk);

  for (const auto size : {319U, 0U}) {
    std::filesystem::resize_file(file, size);
    EXPECT_EQ(reader.Read().status, robot_utils::EdgeTelemetryReadStatus::kInvalidFileSize);
    WritePageToFile(file, MakeValidPage(4U, 2000U, 900U, 500U, 0U));
    const auto read = reader.Read();
    ASSERT_EQ(read.status, robot_utils::EdgeTelemetryReadStatus::kOk);
    EXPECT_EQ(read.snapshot.runq_p99_us, 900U);
  }
}

TEST(EdgeTelemetryMonitorTest, AbiSizeAndStaleSampleDetection) {
  static_assert(sizeof(lm_edge_telemetry_shm) == 320U, "ABI must be 320 bytes");
  static_assert(alignof(lm_edge_telemetry_shm) == 64U, "ABI must be 64-byte aligned");

  TempDir dir;
  const auto shm_file = dir.path() / "edge.shm";
  constexpr std::int64_t kMs = 1000000LL;
  WritePageToFile(shm_file, MakeValidPage(2U, static_cast<std::uint64_t>(1000 * kMs), 800U, 500U, 0U));

  robot_utils::EdgeTelemetryReader reader(shm_file.string());
  robot_utils::EdgeHealthConfig cfg;
  cfg.active_nic_name = "eth0";
  cfg.telemetry_max_age_ms = 2500;
  robot_utils::EdgeTelemetryHealthEvaluator eval(cfg);

  // Sample age = 3000ms > 2500ms -> stale!
  const auto read_res = reader.Read();
  ASSERT_EQ(read_res.status, robot_utils::EdgeTelemetryReadStatus::kOk);
  const auto decision = eval.Evaluate(read_res, 4000 * kMs);
  EXPECT_TRUE(decision.telemetry_stale);
  EXPECT_FALSE(decision.healthy);
  EXPECT_TRUE(decision.stop_new_dispatch);
  EXPECT_DOUBLE_EQ(decision.max_linear_mps, cfg.degraded_max_linear_mps);
}

TEST(EdgeTelemetryMonitorTest, ConsecutiveEvictThenFiveWindowRecoveryAndInodeRemap) {
  TempDir dir;
  const auto shm_file = dir.path() / "edge.shm";
  constexpr std::int64_t kSec = 1000000000LL;

  robot_utils::EdgeTelemetryReader reader(shm_file.string());
  robot_utils::EdgeHealthConfig cfg;
  cfg.active_nic_name = "eth0";
  cfg.runqlat_p99_warn_us = 5000U;
  cfg.evict_windows = 3U;
  cfg.recover_windows = 5U;
  robot_utils::EdgeTelemetryHealthEvaluator eval(cfg);

  // 3 consecutive high-runqlat windows -> degraded on window 3.
  for (int i = 1; i <= 3; ++i) {
    const std::int64_t ts = (10 + i) * kSec;
    WritePageToFile(shm_file, MakeValidPage(static_cast<std::uint32_t>(2 * i),
                                            static_cast<std::uint64_t>(ts), 8000U, 500U, 0U));
    const auto r = reader.Read();
    ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
    const auto d = eval.Evaluate(r, ts + 100000000LL);
    if (i < 3) {
      EXPECT_FALSE(d.stop_new_dispatch);
    } else {
      EXPECT_TRUE(d.stop_new_dispatch);
      EXPECT_FALSE(d.telemetry_stale);
    }
  }

  // Atomic rename (new inode) + repeated timestamp does NOT advance recovery.
  const auto tmp_file = dir.path() / "edge.shm.tmp";
  const std::int64_t t_rec1 = 20 * kSec;
  WritePageToFile(tmp_file, MakeValidPage(10U, static_cast<std::uint64_t>(t_rec1), 500U, 500U, 0U));
  ASSERT_EQ(::rename(tmp_file.c_str(), shm_file.c_str()), 0);

  for (int dup = 0; dup < 3; ++dup) {
    const auto r = reader.Read();
    ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
    const auto d = eval.Evaluate(r, t_rec1 + 100000000LL);
    EXPECT_TRUE(d.stop_new_dispatch);  // Still degraded (only 1 distinct window).
  }

  // 4 more distinct fresh normal windows -> recovers on total 5th window.
  for (int w = 2; w <= 5; ++w) {
    const std::int64_t ts = (20 + w) * kSec;
    WritePageToFile(shm_file, MakeValidPage(static_cast<std::uint32_t>(10 + 2 * w),
                                            static_cast<std::uint64_t>(ts), 500U, 500U, 0U));
    const auto r = reader.Read();
    ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
    const auto d = eval.Evaluate(r, ts + 100000000LL);
    if (w < 5) {
      EXPECT_TRUE(d.stop_new_dispatch);
    } else {
      EXPECT_FALSE(d.stop_new_dispatch);
      EXPECT_TRUE(d.healthy);
    }
  }
}

TEST(EdgeTelemetryMonitorTest, OddSeqReturnsFailureAfterBoundedRetries) {
  TempDir dir;
  const auto shm_file = dir.path() / "odd.shm";
  WritePageToFile(shm_file, MakeValidPage(7U, 1000000000ULL, 500U, 500U, 0U));

  robot_utils::EdgeTelemetryReader reader(shm_file.string());
  const auto r = reader.Read();
  EXPECT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOddSeqOrBusy);
}

TEST(EdgeTelemetryMonitorTest, MonitorGenerationPersistsMonotonicallyAcrossRestarts) {
  TempDir dir;
  const auto state_file = (dir.path() / "monitor.gen").string();
  EXPECT_EQ(robot_utils::LoadAndIncrementMonitorGeneration(state_file), 1U);
  EXPECT_EQ(robot_utils::LoadAndIncrementMonitorGeneration(state_file), 2U);
  EXPECT_EQ(robot_utils::LoadAndIncrementMonitorGeneration(state_file), 3U);

  // Empty path and missing parent directory fail explicitly instead of returning 1.
  const auto empty_res = robot_utils::LoadAndIncrementMonitorGenerationStrict("");
  EXPECT_FALSE(empty_res.ok);
  EXPECT_EQ(empty_res.generation, 0U);

  const auto missing_res = robot_utils::LoadAndIncrementMonitorGenerationStrict(
      (dir.path() / "no_such_subdir" / "monitor.gen").string());
  EXPECT_FALSE(missing_res.ok);
  EXPECT_EQ(missing_res.generation, 0U);

  // Corrupt file and uint64 overflow fail explicitly.
  const auto corrupt_file = (dir.path() / "corrupt.gen").string();
  {
    std::ofstream out(corrupt_file);
    out << "not-a-number\n";
  }
  EXPECT_FALSE(robot_utils::LoadAndIncrementMonitorGenerationStrict(corrupt_file).ok);

  const auto overflow_file = (dir.path() / "overflow.gen").string();
  {
    std::ofstream out(overflow_file);
    out << "18446744073709551615\n";
  }
  EXPECT_FALSE(robot_utils::LoadAndIncrementMonitorGenerationStrict(overflow_file).ok);

  // Concurrent callers serialize via flock and never receive duplicate generations.
  const auto concurrent_file = (dir.path() / "concurrent.gen").string();
  std::vector<std::uint64_t> results(8, 0U);
  std::vector<std::thread> workers;
  for (std::size_t i = 0; i < results.size(); ++i) {
    workers.emplace_back([&, i]() {
      const auto r = robot_utils::LoadAndIncrementMonitorGenerationStrict(concurrent_file);
      results[i] = r.ok ? r.generation : 0U;
    });
  }
  for (auto& t : workers) {
    t.join();
  }
  std::set<std::uint64_t> unique_gens(results.begin(), results.end());
  EXPECT_EQ(unique_gens.size(), results.size());
  EXPECT_EQ(*unique_gens.begin(), 1U);
  EXPECT_EQ(*unique_gens.rbegin(), results.size());
}

TEST(EdgeTelemetryMonitorTest, MonitorIcmpOnlyBitmaskAndTimeoutDegradation) {
  TempDir dir;
  const auto shm_file = dir.path() / "monitor_icmp.shm";
  constexpr std::int64_t kSec = 1000000000LL;

  robot_utils::EdgeTelemetryReader reader(shm_file.string());
  robot_utils::EdgeHealthConfig cfg;
  cfg.active_nic_name = "ens160";
  cfg.evict_windows = 1U;
  robot_utils::EdgeTelemetryHealthEvaluator eval(cfg);

  // Monitor production mask: RTT + TIMEOUT valid, RETRANS intentionally unset.
  auto healthy_page = MakeValidPage(2U, static_cast<std::uint64_t>(10 * kSec), 300U, 500U, 0U, "ens160");
  healthy_page.nics[0].valid_mask = LM_TELEMETRY_NIC_VALID_RTT | LM_TELEMETRY_NIC_VALID_TIMEOUT;
  healthy_page.nics[0].timeout_ppm = 0U;
  WritePageToFile(shm_file, healthy_page);
  auto r = reader.Read();
  ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
  auto d = eval.Evaluate(r, 10 * kSec + 100000000LL);
  EXPECT_TRUE(d.healthy);
  EXPECT_FALSE(d.stop_new_dispatch);
  EXPECT_EQ(d.reason, "edge_telemetry_nominal");

  // Full ICMP timeout: Monitor sets only TIMEOUT valid (1000000 ppm) and leaves RTT unset (0).
  auto timeout_page = MakeValidPage(4U, static_cast<std::uint64_t>(11 * kSec), 300U, 0U, 0U, "ens160");
  timeout_page.nics[0].valid_mask = LM_TELEMETRY_NIC_VALID_TIMEOUT;
  timeout_page.nics[0].timeout_ppm = 1000000U;
  WritePageToFile(shm_file, timeout_page);
  r = reader.Read();
  ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
  d = eval.Evaluate(r, 11 * kSec + 100000000LL);
  EXPECT_FALSE(d.healthy);
  EXPECT_TRUE(d.stop_new_dispatch);
  EXPECT_EQ(d.reason, "edge_telemetry_threshold_exceeded");

  // Empty NIC valid_mask must still fail-closed.
  auto missing_page = MakeValidPage(6U, static_cast<std::uint64_t>(12 * kSec), 300U, 0U, 0U, "ens160");
  missing_page.nics[0].valid_mask = 0U;
  WritePageToFile(shm_file, missing_page);
  r = reader.Read();
  ASSERT_EQ(r.status, robot_utils::EdgeTelemetryReadStatus::kOk);
  d = eval.Evaluate(r, 12 * kSec + 100000000LL);
  EXPECT_FALSE(d.healthy);
  EXPECT_TRUE(d.stop_new_dispatch);
  EXPECT_EQ(d.reason, "active_nic_metric_missing");
}

}  // namespace
