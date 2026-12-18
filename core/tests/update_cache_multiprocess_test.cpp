#include "test_support.h"

#include "../src/foundation/system.h"
#include "../src/update_cache.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

class ScopedTempDir {
 public:
  explicit ScopedTempDir(const std::string& label) {
    static int seq = 0;
#if defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    path_ = std::filesystem::temp_directory_path() /
            ("dazzle-mp-cache-test-" + label + "-" + std::to_string(pid) + "-" +
             std::to_string(++seq));
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  std::string str() const { return path_.u8string(); }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

bool WriteText(const std::filesystem::path& path, const std::string& content) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
}

#if defined(_WIN32)

std::wstring Widen(const std::string& value) {
  if (value.empty()) {
    return std::wstring();
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
  std::wstring wide(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), wide.data(),
                      length);
  return wide;
}

class ChildLockProcess {
 public:
  ChildLockProcess() = default;
  ~ChildLockProcess() {
    if (running_) {
      KillAndWait();
    }
    ClosePipes();
  }

  bool StartAndWaitLocked(const std::vector<std::string>& args) {
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE child_stdin_read = nullptr;
    HANDLE child_stdout_write = nullptr;
    if (!CreatePipe(&child_stdin_read, &stdin_write_, &sa, 0)) {
      return false;
    }
    SetHandleInformation(stdin_write_, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&stdout_read_, &child_stdout_write, &sa, 0)) {
      CloseHandle(child_stdin_read);
      return false;
    }
    SetHandleInformation(stdout_read_, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + Widen(DAZZLE_CACHE_LOCK_HELPER_PATH) + L"\"";
    for (const std::string& arg : args) {
      cmd += L" \"" + Widen(arg) + L"\"";
    }
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_stdin_read;
    si.hStdOutput = child_stdout_write;
    si.hStdError = child_stdout_write;

    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(Widen(DAZZLE_CACHE_LOCK_HELPER_PATH).c_str(), mutable_cmd.data(),
                                   nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                                   &pi);
    CloseHandle(child_stdin_read);
    CloseHandle(child_stdout_write);
    if (!ok) {
      ClosePipes();
      return false;
    }
    CloseHandle(pi.hThread);
    process_ = pi.hProcess;
    running_ = true;

    std::string line;
    char ch = 0;
    DWORD got = 0;
    while (ReadFile(stdout_read_, &ch, 1, &got, nullptr) && got == 1) {
      if (ch == '\n') {
        break;
      }
      if (ch != '\r') {
        line.push_back(ch);
      }
    }
    return line == "LOCKED";
  }

  void KillAndWait() {
    if (!running_) {
      return;
    }
    TerminateProcess(process_, 9);
    WaitForSingleObject(process_, 10000);
    CloseHandle(process_);
    process_ = nullptr;
    running_ = false;
    ClosePipes();
  }

  void ReleaseAndWait() {
    if (!running_) {
      return;
    }
    if (stdin_write_ != nullptr) {
      CloseHandle(stdin_write_);
      stdin_write_ = nullptr;
    }
    WaitForSingleObject(process_, 10000);
    CloseHandle(process_);
    process_ = nullptr;
    running_ = false;
    ClosePipes();
  }

 private:
  void ClosePipes() {
    if (stdin_write_ != nullptr) {
      CloseHandle(stdin_write_);
      stdin_write_ = nullptr;
    }
    if (stdout_read_ != nullptr) {
      CloseHandle(stdout_read_);
      stdout_read_ = nullptr;
    }
  }

  HANDLE process_ = nullptr;
  HANDLE stdin_write_ = nullptr;
  HANDLE stdout_read_ = nullptr;
  bool running_ = false;
};

#else

class ChildLockProcess {
 public:
  ChildLockProcess() = default;
  ~ChildLockProcess() {
    if (pid_ > 0) {
      KillAndWait();
    }
    ClosePipes();
  }

  bool StartAndWaitLocked(const std::vector<std::string>& args) {
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (pipe(in_pipe) != 0) {
      return false;
    }
    if (pipe(out_pipe) != 0) {
      close(in_pipe[0]);
      close(in_pipe[1]);
      return false;
    }

    const pid_t pid = fork();
    if (pid < 0) {
      close(in_pipe[0]);
      close(in_pipe[1]);
      close(out_pipe[0]);
      close(out_pipe[1]);
      return false;
    }
    if (pid == 0) {
      dup2(in_pipe[0], STDIN_FILENO);
      dup2(out_pipe[1], STDOUT_FILENO);
      close(in_pipe[0]);
      close(in_pipe[1]);
      close(out_pipe[0]);
      close(out_pipe[1]);
      std::vector<char*> argv;
      std::string exe = DAZZLE_CACHE_LOCK_HELPER_PATH;
      argv.push_back(exe.data());
      std::vector<std::string> owned = args;
      for (std::string& a : owned) {
        argv.push_back(a.data());
      }
      argv.push_back(nullptr);
      execv(exe.c_str(), argv.data());
      _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    stdin_write_ = in_pipe[1];
    stdout_read_ = out_pipe[0];
    pid_ = pid;

    std::string line;
    char ch = 0;
    while (read(stdout_read_, &ch, 1) == 1) {
      if (ch == '\n') {
        break;
      }
      line.push_back(ch);
    }
    return line == "LOCKED";
  }

  void KillAndWait() {
    if (pid_ <= 0) {
      return;
    }
    kill(pid_, SIGKILL);
    int status = 0;
    waitpid(pid_, &status, 0);
    pid_ = -1;
    ClosePipes();
  }

  void ReleaseAndWait() {
    if (pid_ <= 0) {
      return;
    }
    if (stdin_write_ >= 0) {
      close(stdin_write_);
      stdin_write_ = -1;
    }
    int status = 0;
    waitpid(pid_, &status, 0);
    pid_ = -1;
    ClosePipes();
  }

 private:
  void ClosePipes() {
    if (stdin_write_ >= 0) {
      close(stdin_write_);
      stdin_write_ = -1;
    }
    if (stdout_read_ >= 0) {
      close(stdout_read_);
      stdout_read_ = -1;
    }
  }

  pid_t pid_ = -1;
  int stdin_write_ = -1;
  int stdout_read_ = -1;
};

#endif

}  // namespace

DAZZLE_TEST(cross_process_lock_contention_and_crash_recovery) {
  ScopedTempDir temp("contention-crash");

  dazzle_updater::AssetCacheDescriptor desc_a;
  desc_a.app_identity = "bundle:com.example.same-app";
  desc_a.version = "2.0.0";
  desc_a.channel = "stable";
  desc_a.distribution = "standalone";
  desc_a.platform = "macos";
  desc_a.arch = "arm64";
  desc_a.format = "zip";
  desc_a.download_url = "https://cdn.example.com/update.zip";
  desc_a.signature = "sig";
  desc_a.file_name = "update.zip";

  dazzle_updater::AssetCacheDescriptor desc_b = desc_a;
  desc_b.app_identity = "bundle:com.example.other-app";

  const auto paths_a = dazzle_updater::ComputeAssetCachePaths(temp.str(), desc_a);
  const auto paths_b = dazzle_updater::ComputeAssetCachePaths(temp.str(), desc_b);
  std::string err;
  EXPECT_TRUE(dazzle_updater::EnsureAssetCacheDirectories(paths_a, &err));
  EXPECT_TRUE(dazzle_updater::EnsureAssetCacheDirectories(paths_b, &err));

  ChildLockProcess child;
  EXPECT_TRUE(child.StartAndWaitLocked({"hold-exclusive", paths_a.app_lock_path, paths_a.part_path}));

  // Same app in another process is blocked with kBusy.
  std::unique_ptr<dazzle_updater::FileLock> lock_a;
  EXPECT_EQ(dazzle_updater::TryAcquireFileLock(paths_a.app_lock_path, true, &lock_a),
            dazzle_updater::FileLockStatus::kBusy);

  // Different app in the same base cache directory is NOT blocked.
  std::unique_ptr<dazzle_updater::FileLock> lock_b;
  EXPECT_EQ(dazzle_updater::TryAcquireFileLock(paths_b.app_lock_path, true, &lock_b),
            dazzle_updater::FileLockStatus::kAcquired);
  lock_b.reset();

  // Abruptly killing the lock holder lets the OS recover the lock immediately.
  EXPECT_TRUE(std::filesystem::is_regular_file(std::filesystem::u8path(paths_a.part_path)));
  child.KillAndWait();

  EXPECT_EQ(dazzle_updater::TryAcquireFileLock(paths_a.app_lock_path, true, &lock_a),
            dazzle_updater::FileLockStatus::kAcquired);
  dazzle_updater::PruneUnusedAssets(paths_a.app_dir, paths_a.asset_key);
  EXPECT_FALSE(std::filesystem::exists(std::filesystem::u8path(paths_a.part_path)));
}

DAZZLE_TEST(cross_process_prune_never_deletes_other_instance_in_use_asset) {
  ScopedTempDir temp("in-use-prune");
  const std::filesystem::path app_dir = temp.path() / "apps" / "demo-app";
  const std::filesystem::path in_use_dir = app_dir / "assets" / "asset_in_use";
  const std::filesystem::path abandoned_dir = app_dir / "assets" / "asset_abandoned";
  const std::filesystem::path current_dir = app_dir / "assets" / "asset_current";

  EXPECT_TRUE(WriteText(in_use_dir / "update.zip", "in-use-bytes"));
  EXPECT_TRUE(WriteText(abandoned_dir / "update.zip", "stale-bytes"));
  EXPECT_TRUE(WriteText(current_dir / "update.zip", "new-bytes"));

  ChildLockProcess holder;
  EXPECT_TRUE(holder.StartAndWaitLocked(
      {"hold-shared", (in_use_dir / "asset.lock").u8string()}));

  std::unique_ptr<dazzle_updater::FileLock> app_lock;
  EXPECT_EQ(dazzle_updater::TryAcquireFileLock((app_dir / "update.lock").u8string(), true, &app_lock),
            dazzle_updater::FileLockStatus::kAcquired);

  dazzle_updater::PruneUnusedAssets(app_dir.u8string(), "asset_current");

  // Live holder's staged asset MUST survive pruning; unlocked stale asset is pruned.
  EXPECT_TRUE(std::filesystem::is_regular_file(in_use_dir / "update.zip"));
  EXPECT_FALSE(std::filesystem::exists(abandoned_dir));
  EXPECT_TRUE(std::filesystem::is_regular_file(current_dir / "update.zip"));

  // Once the other instance exits, the previously held asset can be cleaned up safely.
  holder.ReleaseAndWait();
  dazzle_updater::PruneUnusedAssets(app_dir.u8string(), "asset_current");
  EXPECT_FALSE(std::filesystem::exists(in_use_dir));
  EXPECT_TRUE(std::filesystem::is_regular_file(current_dir / "update.zip"));
}
