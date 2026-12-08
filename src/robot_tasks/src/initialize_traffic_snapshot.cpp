#include "robot_tasks/traffic_wal_store.hpp"

#include <cerrno>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr int kDirectoryFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

template <typename Operation>
int RetryInterrupted(Operation operation) {
  int result;
  do {
    result = operation();
  } while (result == -1 && errno == EINTR);
  return result;
}

class DirectoryFd {
 public:
  explicit DirectoryFd(int fd) : fd_(fd) {}
  DirectoryFd(const DirectoryFd&) = delete;
  DirectoryFd& operator=(const DirectoryFd&) = delete;
  ~DirectoryFd() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }

  int Get() const { return fd_; }
  void Reset(int fd) {
    close(fd_);
    fd_ = fd;
  }

 private:
  int fd_;
};

int ReportIoError(const char* operation, int error) {
  std::cerr << operation << ": " << std::generic_category().message(error) << '\n';
  return 1;
}

void PrintUsage(std::ostream& output) {
  output << "Usage: initialize_traffic_snapshot --confirm-empty-site <new-directory>\n"
         << "Traffic control must be offline. The operator must confirm that the site "
            "has no occupied resources before running this tool.\n"
         << "Specify a new directory within an existing controlled parent directory.\n"
         << "During initialization, only trusted operators or processes may modify the "
            "relevant directory entries, and the new directory must not be renamed, "
            "replaced, or removed.\n";
}

int Initialize(std::string_view path) {
  const auto last_separator = path.rfind('/');
  const auto basename_offset = last_separator == std::string_view::npos ? 0 : last_separator + 1;
  const std::string basename(path.substr(basename_offset));
  if (basename.empty() || basename == "." || basename == "..") {
    std::cerr << "The final path component must name a new directory.\n";
    return 1;
  }

  DirectoryFd parent(RetryInterrupted([&] {
    return open(path.front() == '/' ? "/" : ".", kDirectoryFlags);
  }));
  if (parent.Get() < 0) {
    return ReportIoError("open starting directory", errno);
  }

  auto components = path.substr(0, basename_offset);
  while (!components.empty()) {
    const auto separator = components.find('/');
    const auto component = components.substr(0, separator);
    components.remove_prefix(separator + 1);
    if (component == "..") {
      std::cerr << "Parent traversal (..) is not allowed.\n";
      return 1;
    }
    if (component.empty() || component == ".") {
      continue;
    }
    const std::string name(component);
    const int next = RetryInterrupted([&] {
      return openat(parent.Get(), name.c_str(), kDirectoryFlags);
    });
    if (next < 0) {
      return ReportIoError("open parent directory component", errno);
    }
    parent.Reset(next);
  }

  // Set a process-local mask so the requested owner permissions survive any inherited umask.
  umask(0077);
  if (mkdirat(parent.Get(), basename.c_str(), 0700) < 0) {
    return ReportIoError("create new snapshot directory", errno);
  }

  const DirectoryFd directory(RetryInterrupted([&] {
    return openat(parent.Get(), basename.c_str(), kDirectoryFlags);
  }));
  if (directory.Get() < 0) {
    return ReportIoError("open new snapshot directory", errno);
  }
  // Save accepts a path. Anchor its relative lookup to the directory just opened.
  if (RetryInterrupted([&] { return fchdir(directory.Get()); }) < 0) {
    return ReportIoError("enter new snapshot directory", errno);
  }

  robot_tasks::TrafficWalStore store(".");
  const auto result = store.Save({1, {}});
  if (result.status != robot_tasks::TrafficWalStatus::Persisted) {
    std::cerr << "save initial traffic snapshot: " << result.reason << '\n';
    return 1;
  }
  if (RetryInterrupted([&] { return fsync(parent.Get()); }) < 0) {
    return ReportIoError("fsync parent of new snapshot directory", errno);
  }

  std::cout << "Initialized empty traffic snapshot at epoch 1.\n";
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    PrintUsage(std::cout);
    return 0;
  }
  if (argc != 3 || std::string_view(argv[1]) != "--confirm-empty-site") {
    PrintUsage(std::cerr);
    return 1;
  }
  return Initialize(argv[2]);
}
