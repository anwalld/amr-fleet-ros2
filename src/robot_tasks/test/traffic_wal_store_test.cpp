#include "robot_tasks/traffic_wal_store.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using robot_tasks::TrafficWalResult;
using robot_tasks::TrafficWalSnapshot;
using robot_tasks::TrafficWalStatus;
using robot_tasks::TrafficWalStore;

// 私有文件名只用于独立测试构造磁盘故障。
constexpr char kCanonical[] = "traffic.snapshot";
constexpr char kTemporary[] = "traffic.snapshot.new";

void Require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixture {
 public:
  explicit Fixture(const fs::path& run_dir) {
    std::string pattern = (run_dir / "traffic-wal-test.XXXXXX").string();
    Require(mkdtemp(pattern.data()) != nullptr, "mkdtemp in RUN_DIR failed");
    directory = pattern;
  }
  ~Fixture() {
    std::error_code error;
    fs::remove_all(directory, error);
  }

  fs::path directory;
};

TrafficWalSnapshot Sample() {
  return {41, {{"edge A\n/北", {"车 A\t: ", 7}},
               {std::string("node\0B", 6), {std::string("car\0B", 5), 19}}}};
}

void RequirePersisted(const TrafficWalResult& result) {
  Require(result.status == TrafficWalStatus::Persisted && result.reason.empty(),
          "expected durable persistence, got " + result.reason);
}

void RequireClosed(const TrafficWalResult& result, const std::string& reason) {
  Require(result.status == TrafficWalStatus::FailClosed && !result.snapshot &&
              result.reason.find(reason) != std::string::npos,
          "expected fail-closed with no snapshot (" + reason + "), got " + result.reason);
}

void RequireRecovered(const TrafficWalResult& result, std::uint64_t epoch) {
  RequirePersisted(result);
  Require(result.snapshot && result.snapshot->service_epoch == epoch, "wrong recovered epoch");
  const auto expected = Sample();
  const auto& recovered = *result.snapshot;
  Require(recovered.resources.size() == expected.resources.size(), "wrong resource count");
  for (const auto& [id, occupancy] : expected.resources) {
    const auto found = recovered.resources.find(id);
    Require(found != recovered.resources.end() && found->second.owner_id == occupancy.owner_id &&
                found->second.revision == occupancy.revision,
            "resource, owner or revision changed");
  }
}

std::string ReadBytes(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  Require(input.is_open(), "open fixture for reading failed");
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void WriteBytes(const fs::path& path, const std::string& bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  output.close();
  Require(output.good(), "write fixture failed");
}

void EpochRestart(const fs::path& run_dir) {
  const Fixture fixture(run_dir);
  const auto path = fixture.directory.string();
  {
    TrafficWalStore initial(path);
    RequirePersisted(initial.Save(Sample()));
  }
  {
    TrafficWalStore first_restart(path);
    RequireRecovered(first_restart.Recover(), 42);
  }
  {
    TrafficWalStore second_restart(path);
    RequireRecovered(second_restart.Recover(), 43);
    Require(!fs::exists(fixture.directory / kTemporary), "successful save left a temporary file");
  }

  auto maximum = Sample();
  maximum.service_epoch = std::numeric_limits<std::uint64_t>::max();
  {
    TrafficWalStore initial(path);
    RequirePersisted(initial.Save(maximum));
  }
  const auto canonical_path = fixture.directory / kCanonical;
  const auto before = ReadBytes(canonical_path);
  TrafficWalStore overflow(path);
  RequireClosed(overflow.Recover(), "epoch overflow");
  Require(ReadBytes(canonical_path) == before, "overflow rewrote the snapshot");
}

void CrcFailClosed(const fs::path& run_dir) {
  const Fixture fixture(run_dir);
  const auto path = fixture.directory.string();
  {
    TrafficWalStore initial(path);
    RequirePersisted(initial.Save(Sample()));
  }
  const auto canonical_path = fixture.directory / kCanonical;
  const auto temporary_path = fixture.directory / kTemporary;
  const auto valid = ReadBytes(canonical_path);
  Require(valid.size() > 10, "snapshot fixture unexpectedly short");
  auto corrupt = valid;
  corrupt[10] ^= 1;
  WriteBytes(temporary_path, valid);
  WriteBytes(canonical_path, corrupt);
  {
    TrafficWalStore bad_crc(path);
    RequireClosed(bad_crc.Recover(), "CRC mismatch");
    RequireClosed(bad_crc.Save(Sample()), "CRC mismatch");
  }
  Require(ReadBytes(canonical_path) == corrupt, "CRC failure rewrote corrupt canonical");
  Require(ReadBytes(temporary_path) == valid, "CRC failure changed unrelated temporary file");

  fs::remove(canonical_path);
  {
    TrafficWalStore missing(path);
    RequireClosed(missing.Recover(), "stat canonical");
    RequireClosed(missing.Save(Sample()), "stat canonical");
  }
  Require(!fs::exists(canonical_path), "orphaned temporary file implicitly initialized canonical");
  Require(ReadBytes(temporary_path) == valid, "missing canonical changed orphaned temporary file");

  fs::remove(temporary_path);
  for (const auto& damaged : {valid.substr(0, valid.size() - 1), valid + "trailing bytes"}) {
    WriteBytes(canonical_path, damaged);
    TrafficWalStore bad_data(path);
    RequireClosed(bad_data.Recover(), "snapshot");
    Require(ReadBytes(canonical_path) == damaged, "malformed snapshot was rewritten");
  }
}

void DisabledNoIo(const fs::path& run_dir) {
  const Fixture fixture(run_dir);
  const auto previous = fs::current_path();
  fs::current_path(fixture.directory);
  TrafficWalStore disabled("");
  const auto recovery = disabled.Recover();
  const auto save = disabled.Save(Sample());
  fs::current_path(previous);
  for (const auto* result : {&recovery, &save}) {
    Require(result->status == TrafficWalStatus::Disabled && !result->snapshot &&
                result->reason.empty(),
            "empty directory did not disable persistence");
  }
  Require(fs::is_empty(fixture.directory), "disabled store created files");
}

template <typename Operation>
TrafficWalResult WithFileSizeLimit(Operation operation) {
  struct rlimit original {};
  Require(getrlimit(RLIMIT_FSIZE, &original) == 0, "getrlimit(RLIMIT_FSIZE) failed");
  struct sigaction ignore {};
  struct sigaction previous {};
  ignore.sa_handler = SIG_IGN;
  sigemptyset(&ignore.sa_mask);
  Require(sigaction(SIGXFSZ, &ignore, &previous) == 0, "ignore SIGXFSZ failed");
  auto limited = original;
  limited.rlim_cur = 1;
  Require(setrlimit(RLIMIT_FSIZE, &limited) == 0, "setrlimit(RLIMIT_FSIZE) failed");
  auto result = operation();
  const int restored_limit = setrlimit(RLIMIT_FSIZE, &original);
  const int restored_signal = sigaction(SIGXFSZ, &previous, nullptr);
  Require(restored_limit == 0 && restored_signal == 0, "restore file size limit or signal failed");
  return result;
}

TrafficWalResult SaveWithFileSizeLimit(TrafficWalStore& store, const TrafficWalSnapshot& snapshot) {
  return WithFileSizeLimit([&] { return store.Save(snapshot); });
}

void IoFailClosed(const fs::path& run_dir) {
  const Fixture fixture(run_dir);
  const auto path = fixture.directory.string();
  const auto canonical_path = fixture.directory / kCanonical;
  const auto temporary_path = fixture.directory / kTemporary;
  auto replacement = Sample();
  replacement.service_epoch = 99;
  {
    TrafficWalStore writer(path);
    RequirePersisted(writer.Save(Sample()));
    const auto valid = ReadBytes(canonical_path);
    RequireClosed(SaveWithFileSizeLimit(writer, replacement), "write temporary snapshot");
    Require(!fs::exists(temporary_path), "failed write left its own temporary file");
    RequireClosed(writer.Save(replacement), "write temporary snapshot");
    RequireClosed(writer.Recover(), "write temporary snapshot");
    Require(ReadBytes(canonical_path) == valid, "failed write altered valid canonical");
  }
  {
    TrafficWalStore reader(path);
    RequireRecovered(reader.Recover(), 42);
  }

  const auto outside_directory = fixture.directory / "outside";
  fs::create_directory(outside_directory);
  const auto outside = outside_directory / kCanonical;
  fs::copy_file(canonical_path, outside);
  const auto valid = ReadBytes(outside);

  fs::create_symlink(outside, temporary_path);
  {
    TrafficWalStore writer(path);
    RequireClosed(writer.Save(replacement), "create temporary snapshot");
    Require(fs::is_symlink(temporary_path), "failed save cleaned up someone else's temporary link");
    Require(ReadBytes(canonical_path) == valid, "temporary link caused a canonical rewrite");
    Require(ReadBytes(outside) == valid, "temporary link target changed");
  }

  fs::remove(temporary_path);
  fs::remove(canonical_path);
  fs::create_symlink(outside, canonical_path);
  {
    TrafficWalStore reader(path);
    RequireClosed(reader.Recover(), "regular file");
    TrafficWalStore writer(path);
    RequireClosed(writer.Save(replacement), "regular file");
  }
  Require(fs::is_symlink(canonical_path) && ReadBytes(outside) == valid,
          "canonical link or its target changed");

  const auto linked_directory = fixture.directory / "linked";
  fs::create_directory_symlink(outside_directory, linked_directory);
  TrafficWalStore linked(linked_directory.string() + "/");
  RequireClosed(linked.Recover(), "open snapshot directory");
  Require(ReadBytes(outside) == valid, "directory link target changed");

  const auto absent_directory = fixture.directory / "absent";
  TrafficWalStore absent(absent_directory.string());
  RequireClosed(absent.Save(replacement), "open snapshot directory");
  Require(!fs::exists(absent_directory), "save created a missing storage directory");
}

TrafficWalSnapshot SeedAndRecover(const fs::path& directory, TrafficWalStore& store) {
  {
    TrafficWalStore initial(directory.string());
    RequirePersisted(initial.Save(Sample()));
  }
  auto result = store.Recover();
  RequireRecovered(result, 42);
  return *result.snapshot;
}

void RequireUpdateRemainsClosed(TrafficWalStore& store, const TrafficWalSnapshot& candidate,
                                const TrafficWalResult& first_failure, const std::string& reason) {
  RequireClosed(first_failure, reason);
  for (const auto& result : {store.Update(candidate), store.Recover()}) {
    RequireClosed(result, first_failure.reason);
    Require(result.reason == first_failure.reason, "store changed its latched reason");
  }
}

void RuntimeUpdateRestart(const fs::path& run_dir) {
  const Fixture fixture(run_dir);
  const auto path = fixture.directory.string();
  {
    TrafficWalStore store(path);
    auto candidate = SeedAndRecover(fixture.directory, store);
    candidate.resources = {{"new edge", {"new owner", 23}}};
    const auto update = store.Update(candidate);
    RequirePersisted(update);
    Require(!update.snapshot, "Update returned a recovery snapshot");
    Require(!fs::exists(fixture.directory / kTemporary), "successful Update left a temporary file");
  }
  {
    TrafficWalStore store(path);
    auto recovered = store.Recover();
    RequirePersisted(recovered);
    Require(recovered.snapshot && recovered.snapshot->service_epoch == 43 &&
                recovered.snapshot->resources.size() == 1,
            "nonempty update did not survive restart at the same epoch");
    auto& candidate = *recovered.snapshot;
    const auto updated = candidate.resources.find("new edge");
    Require(updated != candidate.resources.end() && updated->second.owner_id == "new owner" &&
                updated->second.revision == 23,
            "restart did not read updated occupancy");
    candidate.resources.clear();
    const auto update = store.Update(candidate);
    RequirePersisted(update);
    Require(!update.snapshot, "clear Update returned a recovery snapshot");
    Require(!fs::exists(fixture.directory / kTemporary), "clear Update left a temporary file");
  }
  TrafficWalStore store(path);
  const auto recovered = store.Recover();
  RequirePersisted(recovered);
  Require(recovered.snapshot && recovered.snapshot->service_epoch == 44 &&
              recovered.snapshot->resources.empty(),
          "clear update did not survive restart");
}

void RuntimeUpdatePreconditions(const fs::path& run_dir) {
  {
    const Fixture fixture(run_dir);
    const auto previous = fs::current_path();
    fs::current_path(fixture.directory);
    TrafficWalStore disabled("");
    const auto result = disabled.Update({});
    fs::current_path(previous);
    Require(result.status == TrafficWalStatus::Disabled && !result.snapshot && result.reason.empty(),
            "empty directory did not disable Update before Recover");
    Require(fs::is_empty(fixture.directory), "disabled Update touched disk");

    TrafficWalStore unopened(fixture.directory.string());
    const auto candidate = Sample();
    RequireUpdateRemainsClosed(unopened, candidate, unopened.Update(candidate), "requires a successful Recover");
    Require(fs::is_empty(fixture.directory), "Update before Recover initialized the directory");
  }
  {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto before = ReadBytes(canonical);
    const auto rejected = store.Save({recovered.service_epoch, {}});
    RequireUpdateRemainsClosed(store, recovered, rejected, "Save is forbidden after Recover");
    Require(ReadBytes(canonical) == before && !fs::exists(fixture.directory / kTemporary),
            "Save after Recover modified snapshot files");
  }

  const auto check_candidate = [&](const TrafficWalSnapshot& candidate, const std::string& reason) {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto before = ReadBytes(canonical);
    RequireUpdateRemainsClosed(store, recovered, store.Update(candidate), reason);
    Require(ReadBytes(canonical) == before && !fs::exists(fixture.directory / kTemporary),
            "invalid candidate modified snapshot files");
  };
  check_candidate({43, {}}, "candidate service epoch");
  check_candidate({0, {}}, "epoch must be nonzero");
  check_candidate({42, {{"", {"owner", 1}}}}, "resource ID");
  check_candidate({42, {{"edge", {"", 1}}}}, "owner");
  check_candidate({42, {{"edge", {"owner", 0}}}}, "nonzero revision");
}

std::string WithTrailingData(std::string bytes) {
  bytes.resize(bytes.size() - sizeof(std::uint32_t));
  bytes += "trailing bytes";
  // 重算 CRC，让测试通过校验和检查并实际走到尾随数据分支。
  std::uint32_t crc = 0xffffffffU;
  for (unsigned char byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
  }
  crc = ~crc;
  for (std::size_t i = 0; i < sizeof(crc); ++i) {
    bytes.push_back(static_cast<char>(crc & 0xff));
    crc >>= 8;
  }
  return bytes;
}

void RuntimeUpdateDamagedCanonical(const fs::path& run_dir) {
  const auto check_bytes = [&](auto damage, const std::string& reason) {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto damaged = damage(ReadBytes(canonical));
    WriteBytes(canonical, damaged);
    RequireUpdateRemainsClosed(store, recovered, store.Update(recovered), reason);
    Require(ReadBytes(canonical) == damaged && !fs::exists(fixture.directory / kTemporary),
            "Update touched malformed snapshot files");
  };
  check_bytes([](std::string bytes) {
    bytes[10] ^= 1;
    return bytes;
  }, "CRC mismatch");
  check_bytes([](const std::string& bytes) { return bytes.substr(0, 4); }, "truncated snapshot");
  check_bytes(WithTrailingData, "unexpected trailing snapshot data");

  for (const bool orphan : {false, true}) {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto temporary = fixture.directory / kTemporary;
    const auto before = ReadBytes(canonical);
    if (orphan) {
      WriteBytes(temporary, before);
    }
    fs::remove(canonical);
    RequireUpdateRemainsClosed(store, recovered, store.Update(recovered), "stat canonical snapshot");
    Require(fs::symlink_status(canonical).type() == fs::file_type::not_found,
            "Update recreated missing canonical");
    Require(orphan ? ReadBytes(temporary) == before : !fs::exists(temporary),
            "Update changed temporary state without canonical");
  }
  {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto target = fixture.directory / "link-target";
    const auto before = ReadBytes(canonical);
    fs::rename(canonical, target);
    fs::create_symlink(target, canonical);
    RequireUpdateRemainsClosed(store, recovered, store.Update(recovered), "regular file");
    Require(fs::is_symlink(canonical) && fs::read_symlink(canonical) == target &&
                ReadBytes(target) == before && !fs::exists(fixture.directory / kTemporary),
            "Update changed the canonical link, its target or temporary path");
  }
  {
    const Fixture fixture(run_dir);
    const Fixture other(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    TrafficWalStore offline(other.directory.string());
    RequirePersisted(offline.Save({43, {}}));
    const auto canonical = fixture.directory / kCanonical;
    const auto different = ReadBytes(other.directory / kCanonical);
    WriteBytes(canonical, different);
    RequireUpdateRemainsClosed(store, recovered, store.Update(recovered), "canonical service epoch");
    Require(ReadBytes(canonical) == different && !fs::exists(fixture.directory / kTemporary),
            "Update overwrote a valid canonical from another epoch");
  }
}

void RuntimeUpdateIoFailClosed(const fs::path& run_dir) {
  for (const bool existing_temporary : {false, true}) {
    const Fixture fixture(run_dir);
    TrafficWalStore store(fixture.directory.string());
    const auto recovered = SeedAndRecover(fixture.directory, store);
    const auto canonical = fixture.directory / kCanonical;
    const auto temporary = fixture.directory / kTemporary;
    const auto before = ReadBytes(canonical);
    const TrafficWalSnapshot candidate{recovered.service_epoch, {}};
    if (existing_temporary) {
      const std::string unrelated = "someone else's temporary file";
      WriteBytes(temporary, unrelated);
      RequireUpdateRemainsClosed(store, candidate, store.Update(candidate), "create temporary snapshot");
      Require(ReadBytes(temporary) == unrelated, "Update changed someone else's temporary file");
    } else {
      const auto failed = WithFileSizeLimit([&] { return store.Update(candidate); });
      RequireUpdateRemainsClosed(store, candidate, failed, "write temporary snapshot");
      Require(!fs::exists(temporary), "failed Update left its own temporary file");
    }
    Require(ReadBytes(canonical) == before, "failed Update modified canonical");
  }
}

void RuntimeUpdateStrict(const fs::path& run_dir) {
  RuntimeUpdateRestart(run_dir);
  RuntimeUpdatePreconditions(run_dir);
  RuntimeUpdateDamagedCanonical(run_dir);
  RuntimeUpdateIoFailClosed(run_dir);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: traffic_wal_store_test RUN_DIR\n";
    return 2;
  }
  try {
    const auto run_dir = fs::canonical(argv[1]);
    EpochRestart(run_dir);
    std::cout << "PASS epoch_restart\n";
    CrcFailClosed(run_dir);
    std::cout << "PASS crc_fail_closed\n";
    DisabledNoIo(run_dir);
    std::cout << "PASS disabled_no_io\n";
    IoFailClosed(run_dir);
    std::cout << "PASS io_fail_closed\n";
    RuntimeUpdateStrict(run_dir);
    std::cout << "PASS runtime_update_strict\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
