#pragma once

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

#include "robot_utils/lm_edge_telemetry_abi.h"

namespace robot_utils {

enum class EdgeTelemetryReadStatus {
  kOk,
  kDisabled,
  kOpenFailed,
  kInvalidFileSize,
  kMmapFailed,
  kOddSeqOrBusy,
  kInvalidHeader,
};

struct EdgeTelemetryReadResult {
  EdgeTelemetryReadStatus status = EdgeTelemetryReadStatus::kDisabled;
  lm_edge_telemetry_shm snapshot{};
  std::string message;
};

inline std::string ExtractTelemetryIfname(const lm_edge_telemetry_nic& nic) {
  char buf[16]{};
  std::memcpy(buf, nic.ifname_words, sizeof(buf));
  buf[sizeof(buf) - 1U] = '\0';
  return std::string(buf);
}

inline std::optional<lm_edge_telemetry_nic> FindActiveNicMetrics(
    const lm_edge_telemetry_shm& snapshot, const std::string& active_nic_name) {
  if (active_nic_name.empty()) {
    return std::nullopt;
  }
  for (std::uint32_t i = 0; i < LM_TELEMETRY_MAX_NICS; ++i) {
    if ((snapshot.valid_mask & LM_TELEMETRY_VALID_NIC(i)) == 0U) {
      continue;
    }
    if (ExtractTelemetryIfname(snapshot.nics[i]) == active_nic_name) {
      return snapshot.nics[i];
    }
  }
  return std::nullopt;
}

class EdgeTelemetryReader {
 public:
  static constexpr std::uint32_t kMaxSeqlockRetries = 100U;

  explicit EdgeTelemetryReader(std::string shm_path) : shm_path_(std::move(shm_path)) {}

  ~EdgeTelemetryReader() { Unmap(); }

  EdgeTelemetryReader(const EdgeTelemetryReader&) = delete;
  EdgeTelemetryReader& operator=(const EdgeTelemetryReader&) = delete;

  bool Enabled() const { return !shm_path_.empty(); }

  EdgeTelemetryReadResult Read() {
    EdgeTelemetryReadResult res;
    if (shm_path_.empty()) {
      res.status = EdgeTelemetryReadStatus::kDisabled;
      res.message = "edge telemetry shm path is empty";
      return res;
    }

    struct stat path_stat {};
    if (::stat(shm_path_.c_str(), &path_stat) != 0) {
      Unmap();
      res.status = EdgeTelemetryReadStatus::kOpenFailed;
      res.message = "stat failed: " + std::string(std::strerror(errno));
      return res;
    }
    // A producer may truncate an existing inode between reads. Do not touch
    // the cached mapping after observing a short file (SIGBUS at size zero).
    if (!S_ISREG(path_stat.st_mode) ||
        path_stat.st_size < static_cast<off_t>(LM_TELEMETRY_SIZE_BYTES)) {
      Unmap();
      res.status = EdgeTelemetryReadStatus::kInvalidFileSize;
      res.message = "telemetry shm file too small or non-regular";
      return res;
    }

    if (mapped_ == nullptr || path_stat.st_dev != mapped_dev_ || path_stat.st_ino != mapped_ino_) {
      const auto map_status = OpenAndMap(res.message);
      if (map_status != EdgeTelemetryReadStatus::kOk) {
        res.status = map_status;
        return res;
      }
    }

    const auto* page = reinterpret_cast<const lm_edge_telemetry_shm*>(mapped_);
    for (std::uint32_t attempt = 0; attempt < kMaxSeqlockRetries; ++attempt) {
      const std::uint32_t seq1 = __atomic_load_n(&page->seq, __ATOMIC_ACQUIRE);
      if ((seq1 & 1U) != 0U) {
        continue;
      }

      lm_edge_telemetry_shm local{};
      // Copy 320-byte page via atomic 64-bit word loads to avoid data-race UB.
      const auto* src_words = reinterpret_cast<const std::uint64_t*>(page);
      auto* dst_words = reinterpret_cast<std::uint64_t*>(&local);
      constexpr std::size_t kWordCount = sizeof(lm_edge_telemetry_shm) / sizeof(std::uint64_t);
      for (std::size_t w = 0; w < kWordCount; ++w) {
        dst_words[w] = __atomic_load_n(&src_words[w], __ATOMIC_RELAXED);
      }

      std::atomic_thread_fence(std::memory_order_acquire);
      const std::uint32_t seq2 = __atomic_load_n(&page->seq, __ATOMIC_ACQUIRE);
      if (seq1 != seq2) {
        continue;
      }

      if (local.magic != LM_TELEMETRY_MAGIC ||
          local.abi_version != LM_TELEMETRY_ABI_VERSION ||
          local.size_bytes != LM_TELEMETRY_SIZE_BYTES) {
        res.status = EdgeTelemetryReadStatus::kInvalidHeader;
        res.message = "invalid telemetry shm magic/version/size";
        return res;
      }

      res.status = EdgeTelemetryReadStatus::kOk;
      res.snapshot = local;
      return res;
    }

    res.status = EdgeTelemetryReadStatus::kOddSeqOrBusy;
    res.message = "telemetry writer busy or stuck at odd seq after 100 retries";
    return res;
  }

 private:
  EdgeTelemetryReadStatus OpenAndMap(std::string& error) {
    Unmap();
    const int fd = ::open(shm_path_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      error = "open failed: " + std::string(std::strerror(errno));
      return EdgeTelemetryReadStatus::kOpenFailed;
    }
    struct stat fd_stat {};
    if (::fstat(fd, &fd_stat) != 0) {
      error = "fstat failed: " + std::string(std::strerror(errno));
      ::close(fd);
      return EdgeTelemetryReadStatus::kOpenFailed;
    }
    if (!S_ISREG(fd_stat.st_mode) || fd_stat.st_size < static_cast<off_t>(LM_TELEMETRY_SIZE_BYTES)) {
      error = "telemetry shm file too small or non-regular";
      ::close(fd);
      return EdgeTelemetryReadStatus::kInvalidFileSize;
    }
    const std::size_t map_len = LM_TELEMETRY_SIZE_BYTES;
    void* ptr = ::mmap(nullptr, map_len, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);
    if (ptr == MAP_FAILED) {
      error = "mmap failed: " + std::string(std::strerror(errno));
      return EdgeTelemetryReadStatus::kMmapFailed;
    }
    mapped_ = ptr;
    mapped_len_ = map_len;
    mapped_dev_ = fd_stat.st_dev;
    mapped_ino_ = fd_stat.st_ino;
    return EdgeTelemetryReadStatus::kOk;
  }

  void Unmap() {
    if (mapped_ != nullptr) {
      ::munmap(mapped_, mapped_len_);
      mapped_ = nullptr;
      mapped_len_ = 0;
      mapped_dev_ = 0;
      mapped_ino_ = 0;
    }
  }

  std::string shm_path_;
  void* mapped_ = nullptr;
  std::size_t mapped_len_ = 0;
  dev_t mapped_dev_ = 0;
  ino_t mapped_ino_ = 0;
};

struct EdgeHealthConfig {
  std::int64_t telemetry_max_age_ms = 2500;
  std::string active_nic_name;
  std::uint32_t runqlat_p99_warn_us = 5000;
  std::uint32_t net_rtt_warn_us = 20000;
  std::uint32_t net_retrans_warn_ppm = 10000;
  std::uint32_t evict_windows = 3;
  std::uint32_t recover_windows = 5;
  double degraded_max_linear_mps = 0.15;
  double degraded_max_angular_radps = 0.30;
  std::int64_t cap_ttl_ms = 1500;
};

struct EdgeHealthEvaluation {
  bool healthy = false;
  bool telemetry_stale = false;
  bool stop_new_dispatch = false;
  double max_linear_mps = 0.0;
  double max_angular_radps = 0.0;
  std::int64_t runq_sample_mono_ns = 0;
  std::int64_t net_sample_mono_ns = 0;
  std::string reason;
};

class EdgeTelemetryHealthEvaluator {
 public:
  explicit EdgeTelemetryHealthEvaluator(EdgeHealthConfig config) : config_(std::move(config)) {}

  EdgeHealthEvaluation Evaluate(const EdgeTelemetryReadResult& read_res,
                                const std::int64_t now_mono_ns) {
    EdgeHealthEvaluation out;
    if (read_res.status != EdgeTelemetryReadStatus::kOk) {
      return MakeStaleOrError(out, "telemetry_read_failed: " + read_res.message);
    }

    const auto& snap = read_res.snapshot;
    if ((snap.valid_mask & LM_TELEMETRY_VALID_RUNQLAT) == 0U) {
      return MakeStaleOrError(out, "runqlat_metric_missing");
    }
    const auto nic_opt = FindActiveNicMetrics(snap, config_.active_nic_name);
    const bool has_nic_rtt =
        nic_opt.has_value() && ((nic_opt->valid_mask & LM_TELEMETRY_NIC_VALID_RTT) != 0U);
    const bool has_nic_retrans =
        nic_opt.has_value() && ((nic_opt->valid_mask & LM_TELEMETRY_NIC_VALID_RETRANS) != 0U);
    const bool has_nic_timeout =
        nic_opt.has_value() && ((nic_opt->valid_mask & LM_TELEMETRY_NIC_VALID_TIMEOUT) != 0U);
    if (!nic_opt.has_value() || (!has_nic_rtt && !has_nic_timeout && !has_nic_retrans)) {
      return MakeStaleOrError(out, "active_nic_metric_missing");
    }

    const std::int64_t max_age_ns = config_.telemetry_max_age_ms * 1000000LL;
    const std::int64_t runq_ts = static_cast<std::int64_t>(snap.runq_sample_mono_ns);
    const std::int64_t net_ts = static_cast<std::int64_t>(nic_opt->sample_mono_ns);
    out.runq_sample_mono_ns = runq_ts;
    out.net_sample_mono_ns = net_ts;

    if (runq_ts <= 0 || net_ts <= 0 ||
        runq_ts > now_mono_ns || net_ts > now_mono_ns ||
        (now_mono_ns - runq_ts) > max_age_ns ||
        (now_mono_ns - net_ts) > max_age_ns) {
      return MakeStaleOrError(out, "telemetry_sample_stale");
    }

    const bool new_window =
        (runq_ts > last_evaluated_runq_ts_) && (net_ts > last_evaluated_net_ts_);
    const bool violated =
        (snap.runq_p99_us > config_.runqlat_p99_warn_us) ||
        (has_nic_rtt && nic_opt->rtt_us > config_.net_rtt_warn_us) ||
        (has_nic_retrans && nic_opt->retrans_ppm > config_.net_retrans_warn_ppm) ||
        (has_nic_timeout && nic_opt->timeout_ppm > config_.net_retrans_warn_ppm);

    if (new_window) {
      last_evaluated_runq_ts_ = runq_ts;
      last_evaluated_net_ts_ = net_ts;
      if (violated) {
        ++consecutive_evict_windows_;
        consecutive_recover_windows_ = 0;
        if (consecutive_evict_windows_ >= std::max<std::uint32_t>(1U, config_.evict_windows)) {
          degraded_ = true;
        }
      } else {
        consecutive_evict_windows_ = 0;
        if (degraded_) {
          ++consecutive_recover_windows_;
          if (consecutive_recover_windows_ >=
              std::max<std::uint32_t>(1U, config_.recover_windows)) {
            degraded_ = false;
            consecutive_recover_windows_ = 0;
          }
        }
      }
    }

    if (degraded_) {
      out.healthy = false;
      out.telemetry_stale = false;
      out.stop_new_dispatch = true;
      out.max_linear_mps = config_.degraded_max_linear_mps;
      out.max_angular_radps = config_.degraded_max_angular_radps;
      out.reason = violated ? "edge_telemetry_threshold_exceeded"
                            : "edge_telemetry_recovering_hysteresis";
      return out;
    }

    out.healthy = !violated;
    out.telemetry_stale = false;
    out.stop_new_dispatch = false;
    out.max_linear_mps = 0.0;
    out.max_angular_radps = 0.0;
    out.reason = violated ? "edge_telemetry_warn_pending_evict" : "edge_telemetry_nominal";
    return out;
  }

  bool Degraded() const { return degraded_; }

 private:
  EdgeHealthEvaluation MakeStaleOrError(EdgeHealthEvaluation& out, std::string reason) {
    degraded_ = true;
    consecutive_recover_windows_ = 0;
    out.healthy = false;
    out.telemetry_stale = true;
    out.stop_new_dispatch = true;
    out.max_linear_mps = config_.degraded_max_linear_mps;
    out.max_angular_radps = config_.degraded_max_angular_radps;
    out.reason = std::move(reason);
    return out;
  }

  EdgeHealthConfig config_;
  bool degraded_ = false;
  std::uint32_t consecutive_evict_windows_ = 0;
  std::uint32_t consecutive_recover_windows_ = 0;
  std::int64_t last_evaluated_runq_ts_ = 0;
  std::int64_t last_evaluated_net_ts_ = 0;
};

struct MonitorGenerationResult {
  bool ok = false;
  std::uint64_t generation = 0U;
  std::string error;
};

// Persist monotonic monitor_generation across SystemMonitorNode restarts via
// flock-serialized read-increment + tmp+fsync+rename+dir fsync. Fails closed on any I/O,
// corruption, or overflow error rather than silently returning generation 1.
inline MonitorGenerationResult LoadAndIncrementMonitorGenerationStrict(
    const std::string& state_path) {
  MonitorGenerationResult res;
  if (state_path.empty()) {
    res.error = "monitor_generation_state_path is empty";
    return res;
  }
  const std::string lock_path = state_path + ".lock";
  const int lock_fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (lock_fd < 0) {
    res.error = "failed to open generation lock file: " + std::string(std::strerror(errno));
    return res;
  }
  while (::flock(lock_fd, LOCK_EX) != 0) {
    if (errno == EINTR) {
      continue;
    }
    res.error = "failed to lock generation file: " + std::string(std::strerror(errno));
    ::close(lock_fd);
    return res;
  }
  struct ScopedLock {
    int fd;
    ~ScopedLock() {
      (void)::flock(fd, LOCK_UN);
      ::close(fd);
    }
  } lock_guard{lock_fd};

  std::uint64_t current = 0U;
  struct stat st {};
  if (::stat(state_path.c_str(), &st) == 0) {
    std::ifstream in(state_path);
    if (!in.is_open()) {
      res.error = "failed to open existing generation file";
      return res;
    }
    std::ostringstream buf;
    buf << in.rdbuf();
    std::string raw = buf.str();
    while (!raw.empty() &&
           (raw.back() == '\n' || raw.back() == '\r' || raw.back() == ' ' || raw.back() == '\t')) {
      raw.pop_back();
    }
    if (raw.empty()) {
      res.error = "corrupt empty generation file";
      return res;
    }
    for (char c : raw) {
      if (c < '0' || c > '9') {
        res.error = "corrupt non-numeric generation file";
        return res;
      }
    }
    try {
      std::size_t idx = 0;
      const unsigned long long parsed = std::stoull(raw, &idx, 10);
      if (idx != raw.size() || parsed == 0ULL) {
        res.error = "corrupt generation value";
        return res;
      }
      current = static_cast<std::uint64_t>(parsed);
    } catch (const std::exception&) {
      res.error = "generation value out of uint64 range";
      return res;
    }
  } else if (errno != ENOENT) {
    res.error = "failed to stat generation file: " + std::string(std::strerror(errno));
    return res;
  }

  if (current == std::numeric_limits<std::uint64_t>::max()) {
    res.error = "monitor generation uint64 overflow";
    return res;
  }
  const std::uint64_t next = current + 1U;
  const std::string tmp_path = state_path + ".new";
  const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    res.error = "failed to open temp generation file: " + std::string(std::strerror(errno));
    return res;
  }
  const std::string payload = std::to_string(next) + "\n";
  const ssize_t written = ::write(fd, payload.data(), payload.size());
  const bool write_ok =
      (written == static_cast<ssize_t>(payload.size())) && (::fsync(fd) == 0);
  const int close_rc = ::close(fd);
  if (!write_ok || close_rc != 0) {
    (void)::unlink(tmp_path.c_str());
    res.error = "failed to write or fsync temp generation file";
    return res;
  }
  if (::rename(tmp_path.c_str(), state_path.c_str()) != 0) {
    (void)::unlink(tmp_path.c_str());
    res.error = "failed to rename generation file: " + std::string(std::strerror(errno));
    return res;
  }
  const auto slash = state_path.find_last_of('/');
  const std::string parent = (slash == std::string::npos) ? "." : state_path.substr(0, slash);
  const int dfd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd < 0) {
    res.error = "failed to open parent dir for fsync";
    return res;
  }
  const int dir_sync_rc = ::fsync(dfd);
  ::close(dfd);
  if (dir_sync_rc != 0) {
    res.error = "failed to fsync parent dir";
    return res;
  }
  res.ok = true;
  res.generation = next;
  return res;
}

inline std::uint64_t LoadAndIncrementMonitorGeneration(const std::string& state_path) {
  const auto res = LoadAndIncrementMonitorGenerationStrict(state_path);
  return res.ok ? res.generation : 0U;
}

}  // namespace robot_utils
