#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace robot_tasks {

struct TrafficWalOccupancy {
  std::string owner_id;
  std::uint64_t revision = 0;
};

struct TrafficWalSnapshot {
  std::uint64_t service_epoch = 0;
  std::map<std::string, TrafficWalOccupancy> resources;
};

enum class TrafficWalStatus { Disabled, Persisted, FailClosed };

struct TrafficWalResult {
  TrafficWalStatus status;
  // 仅 Recover 成功持久化新纪元后携带快照。
  std::optional<TrafficWalSnapshot> snapshot;
  std::string reason;
};

// 调用者串行访问预置目录，并保证目录只有一个写入者。
class TrafficWalStore {
 public:
  explicit TrafficWalStore(std::string directory);
  TrafficWalStore(const TrafficWalStore&) = delete;
  TrafficWalStore& operator=(const TrafficWalStore&) = delete;

  TrafficWalResult Recover();
  // 仅供离线初始化工具和测试夹具使用。同一实例成功 Recover 后禁止调用。
  TrafficWalResult Save(const TrafficWalSnapshot& snapshot);
  // 仅在成功 Recover 后更新当期完整快照。失败后实例持续封控。
  TrafficWalResult Update(const TrafficWalSnapshot& snapshot);

 private:
  TrafficWalResult Fail(std::string reason);

  const std::string directory_;
  std::string failure_;
  std::optional<std::uint64_t> recovered_epoch_;
};

}  // namespace robot_tasks
