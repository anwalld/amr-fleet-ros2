#include "robot_tasks/traffic_wal_store.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace robot_tasks {
namespace {

constexpr char kCanonical[] = "traffic.snapshot";
constexpr char kTemporary[] = "traffic.snapshot.new";
constexpr std::string_view kMagic = "TWAL\x01";
constexpr int kDirectoryFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

template <typename Operation>
auto RetryInterrupted(Operation operation) {
  auto result = operation();
  while (result == -1 && errno == EINTR) {
    result = operation();
  }
  return result;
}

class FileDescriptor {
 public:
  explicit FileDescriptor(int fd) : fd_(fd) {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  ~FileDescriptor() {
    if (fd_ >= 0) {
      const int error = errno;
      close(fd_);
      errno = error;
    }
  }

  int Get() const { return fd_; }
  int Release() { return std::exchange(fd_, -1); }
  void Reset(int fd) {
    close(fd_);
    fd_ = fd;
  }

 private:
  int fd_;
};

std::string IoError(const char* operation, int error) {
  return std::string(operation) + ": " + std::error_code(error, std::generic_category()).message();
}

int OpenDirectory(std::string_view path) {
  if (path.find('\0') != std::string_view::npos) {
    errno = EINVAL;
    return -1;
  }

  FileDescriptor directory(RetryInterrupted([&] {
    return open(path.front() == '/' ? "/" : ".", kDirectoryFlags);
  }));
  if (directory.Get() < 0) {
    return -1;
  }

  // 逐级打开目录，让 O_NOFOLLOW 也约束中间路径分量和末尾斜杠。
  while (!path.empty()) {
    const auto separator = path.find('/');
    const auto component = path.substr(0, separator);
    if (component == "..") {
      errno = EINVAL;
      return -1;
    }
    if (!component.empty() && component != ".") {
      const std::string name(component);
      const int next = RetryInterrupted([&] {
        return openat(directory.Get(), name.c_str(), kDirectoryFlags);
      });
      if (next < 0) {
        return -1;
      }
      directory.Reset(next);
    }
    path.remove_prefix(separator == std::string_view::npos ? path.size() : separator + 1);
  }
  return directory.Release();
}

// 所有整数用小端序。字符串带长度，保留其中的任意字节。
template <typename Unsigned>
void AppendNumber(std::string& bytes, Unsigned value) {
  for (std::size_t i = 0; i < sizeof(Unsigned); ++i) {
    bytes.push_back(static_cast<char>(value & 0xff));
    value >>= 8;
  }
}

template <typename Unsigned>
bool ReadNumber(std::string_view& bytes, Unsigned& value) {
  if (bytes.size() < sizeof(Unsigned)) {
    return false;
  }
  value = 0;
  for (std::size_t i = 0; i < sizeof(Unsigned); ++i) {
    value |= static_cast<Unsigned>(static_cast<unsigned char>(bytes[i])) << (8 * i);
  }
  bytes.remove_prefix(sizeof(Unsigned));
  return true;
}

void AppendString(std::string& bytes, const std::string& value) {
  AppendNumber<std::uint64_t>(bytes, value.size());
  bytes.append(value);
}

bool ReadString(std::string_view& bytes, std::string& value) {
  std::uint64_t length = 0;
  if (!ReadNumber(bytes, length) || length == 0 || length > bytes.size()) {
    return false;
  }
  value.assign(bytes.substr(0, length));
  bytes.remove_prefix(length);
  return true;
}

std::uint32_t Crc32(std::string_view bytes) {
  std::uint32_t crc = 0xffffffffU;
  for (unsigned char byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
  }
  return ~crc;
}

std::string Encode(const TrafficWalSnapshot& snapshot) {
  // 魔数及版本、纪元、条目数、条目，最后追加上述所有字节的 CRC-32。
  std::string bytes(kMagic);
  AppendNumber(bytes, snapshot.service_epoch);
  AppendNumber<std::uint64_t>(bytes, snapshot.resources.size());
  for (const auto& [resource_id, occupancy] : snapshot.resources) {
    AppendString(bytes, resource_id);
    AppendString(bytes, occupancy.owner_id);
    AppendNumber(bytes, occupancy.revision);
  }
  AppendNumber(bytes, Crc32(bytes));
  return bytes;
}

std::string Decode(std::string_view bytes, TrafficWalSnapshot& snapshot) {
  std::uint32_t expected_crc = 0;
  if (bytes.size() < kMagic.size() + sizeof(expected_crc)) {
    return "truncated snapshot";
  }
  auto checksum = bytes.substr(bytes.size() - sizeof(expected_crc));
  ReadNumber(checksum, expected_crc);
  bytes.remove_suffix(sizeof(expected_crc));
  if (Crc32(bytes) != expected_crc) {
    return "snapshot CRC mismatch";
  }
  if (bytes.substr(0, kMagic.size()) != kMagic) {
    return "unsupported snapshot format";
  }
  bytes.remove_prefix(kMagic.size());

  std::uint64_t count = 0;
  if (!ReadNumber(bytes, snapshot.service_epoch) || snapshot.service_epoch == 0 ||
      !ReadNumber(bytes, count)) {
    return "invalid snapshot header";
  }
  for (std::uint64_t i = 0; i < count; ++i) {
    std::string resource_id;
    TrafficWalOccupancy occupancy;
    if (!ReadString(bytes, resource_id) || !ReadString(bytes, occupancy.owner_id) ||
        !ReadNumber(bytes, occupancy.revision) || occupancy.revision == 0) {
      return "invalid snapshot occupancy";
    }
    if (!snapshot.resources.emplace(std::move(resource_id), std::move(occupancy)).second) {
      return "duplicate snapshot resource";
    }
  }
  return bytes.empty() ? "" : "unexpected trailing snapshot data";
}

std::string ValidateCandidate(const TrafficWalSnapshot& snapshot) {
  if (snapshot.service_epoch == 0) {
    return "service epoch must be nonzero";
  }
  for (const auto& [resource_id, occupancy] : snapshot.resources) {
    if (resource_id.empty() || occupancy.owner_id.empty() || occupancy.revision == 0) {
      return "resource ID, owner and nonzero revision are required";
    }
  }
  return {};
}

std::string ValidateCanonical(int directory, bool allow_missing) {
  struct stat metadata {};
  if (RetryInterrupted([&] {
        return fstatat(directory, kCanonical, &metadata, AT_SYMLINK_NOFOLLOW);
      }) < 0) {
    const int error = errno;
    return allow_missing && error == ENOENT ? "" : IoError("stat canonical snapshot", error);
  }
  return S_ISREG(metadata.st_mode) ? "" : "canonical snapshot is not a regular file";
}

std::string ReadSnapshot(int directory, TrafficWalSnapshot& snapshot) {
  if (auto error = ValidateCanonical(directory, false); !error.empty()) {
    return error;
  }
  const FileDescriptor file(RetryInterrupted([&] {
    return openat(directory, kCanonical, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  }));
  if (file.Get() < 0) {
    return IoError("open canonical snapshot", errno);
  }
  struct stat metadata {};
  if (RetryInterrupted([&] { return fstat(file.Get(), &metadata); }) < 0) {
    return IoError("stat opened snapshot", errno);
  }
  if (!S_ISREG(metadata.st_mode)) {
    return "opened snapshot is not a regular file";
  }

  std::string bytes;
  char buffer[8192];
  for (;;) {
    const auto size = RetryInterrupted([&] { return read(file.Get(), buffer, sizeof(buffer)); });
    if (size < 0) {
      return IoError("read canonical snapshot", errno);
    }
    if (size == 0) {
      return Decode(bytes, snapshot);
    }
    bytes.append(buffer, static_cast<std::size_t>(size));
  }
}

std::string WriteTemporary(FileDescriptor& temporary, std::string_view bytes) {
  constexpr auto max_write = static_cast<std::size_t>(std::numeric_limits<ssize_t>::max());
  while (!bytes.empty()) {
    const auto written = RetryInterrupted([&] {
      return write(temporary.Get(), bytes.data(), std::min(bytes.size(), max_write));
    });
    if (written <= 0) {
      return IoError("write temporary snapshot", written == 0 ? EIO : errno);
    }
    bytes.remove_prefix(static_cast<std::size_t>(written));
  }
  if (RetryInterrupted([&] { return fsync(temporary.Get()); }) < 0) {
    return IoError("fsync temporary snapshot", errno);
  }
  // close 出错也禁止发布；文件描述符不可重试关闭。
  if (close(temporary.Release()) < 0) {
    return IoError("close temporary snapshot", errno);
  }
  return {};
}

std::string WriteSnapshot(int directory, const TrafficWalSnapshot& snapshot, bool allow_missing) {
  if (auto error = ValidateCanonical(directory, allow_missing); !error.empty()) {
    return error;
  }
  const auto bytes = Encode(snapshot);
  FileDescriptor temporary(RetryInterrupted([&] {
    return openat(directory, kTemporary,
                  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  }));
  if (temporary.Get() < 0) {
    return IoError("create temporary snapshot", errno);
  }
  if (auto error = WriteTemporary(temporary, bytes); !error.empty()) {
    unlinkat(directory, kTemporary, 0);
    return error;
  }
  if (renameat(directory, kTemporary, directory, kCanonical) < 0) {
    const int error = errno;
    unlinkat(directory, kTemporary, 0);
    return IoError("rename temporary snapshot", error);
  }
  // 原子替换已经发生。此后出错只报告封控，不能撤销或删除 canonical。
  if (RetryInterrupted([&] { return fsync(directory); }) < 0) {
    return IoError("fsync snapshot directory after rename", errno);
  }
  return {};
}

}  // namespace

TrafficWalStore::TrafficWalStore(std::string directory) : directory_(std::move(directory)) {}

TrafficWalResult TrafficWalStore::Fail(std::string reason) {
  failure_ = std::move(reason);
  return {TrafficWalStatus::FailClosed, std::nullopt, failure_};
}

TrafficWalResult TrafficWalStore::Recover() {
  if (directory_.empty()) {
    return {TrafficWalStatus::Disabled, std::nullopt, {}};
  }
  if (!failure_.empty()) {
    return {TrafficWalStatus::FailClosed, std::nullopt, failure_};
  }

  const FileDescriptor directory(OpenDirectory(directory_));
  if (directory.Get() < 0) {
    return Fail(IoError("open snapshot directory", errno));
  }
  TrafficWalSnapshot snapshot;
  if (auto error = ReadSnapshot(directory.Get(), snapshot); !error.empty()) {
    return Fail(std::move(error));
  }
  if (snapshot.service_epoch == std::numeric_limits<std::uint64_t>::max()) {
    return Fail("service epoch overflow");
  }
  ++snapshot.service_epoch;
  if (auto error = WriteSnapshot(directory.Get(), snapshot, false); !error.empty()) {
    return Fail(std::move(error));
  }
  recovered_epoch_ = snapshot.service_epoch;
  return {TrafficWalStatus::Persisted, std::move(snapshot), {}};
}

TrafficWalResult TrafficWalStore::Save(const TrafficWalSnapshot& snapshot) {
  if (directory_.empty()) {
    return {TrafficWalStatus::Disabled, std::nullopt, {}};
  }
  if (!failure_.empty()) {
    return {TrafficWalStatus::FailClosed, std::nullopt, failure_};
  }

  if (recovered_epoch_) {
    return Fail("offline Save is forbidden after Recover");
  }
  if (auto error = ValidateCandidate(snapshot); !error.empty()) {
    return Fail(std::move(error));
  }

  const FileDescriptor directory(OpenDirectory(directory_));
  if (directory.Get() < 0) {
    return Fail(IoError("open snapshot directory", errno));
  }
  if (auto error = WriteSnapshot(directory.Get(), snapshot, true); !error.empty()) {
    return Fail(std::move(error));
  }
  return {TrafficWalStatus::Persisted, std::nullopt, {}};
}

TrafficWalResult TrafficWalStore::Update(const TrafficWalSnapshot& snapshot) {
  if (directory_.empty()) {
    return {TrafficWalStatus::Disabled, std::nullopt, {}};
  }
  if (!failure_.empty()) {
    return {TrafficWalStatus::FailClosed, std::nullopt, failure_};
  }

  if (!recovered_epoch_) {
    return Fail("Update requires a successful Recover");
  }
  if (auto error = ValidateCandidate(snapshot); !error.empty()) {
    return Fail(std::move(error));
  }
  if (snapshot.service_epoch != *recovered_epoch_) {
    return Fail("candidate service epoch does not match recovered epoch");
  }

  const FileDescriptor directory(OpenDirectory(directory_));
  if (directory.Get() < 0) {
    return Fail(IoError("open snapshot directory", errno));
  }
  TrafficWalSnapshot canonical;
  if (auto error = ReadSnapshot(directory.Get(), canonical); !error.empty()) {
    return Fail(std::move(error));
  }
  if (canonical.service_epoch != *recovered_epoch_) {
    return Fail("canonical service epoch does not match recovered epoch");
  }
  if (auto error = WriteSnapshot(directory.Get(), snapshot, false); !error.empty()) {
    return Fail(std::move(error));
  }
  return {TrafficWalStatus::Persisted, std::nullopt, {}};
}

}  // namespace robot_tasks
