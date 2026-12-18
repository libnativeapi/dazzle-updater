// Cross-process helper for update_cache_multiprocess_test.cpp.
// Acquires an OS file lock via TryAcquireFileLock(), signals "LOCKED\n" on stdout, and
// holds the lock until stdin closes or the parent abruptly terminates the process.

#include "../src/foundation/system.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

int main(int argc, char** argv) {
  if (argc < 3) {
    return 2;
  }
  const std::string mode = argv[1];
  const std::string lock_path = argv[2];
  const bool exclusive = (mode == "hold-exclusive");
  if (!exclusive && mode != "hold-shared") {
    return 2;
  }

  std::unique_ptr<dazzle_updater::FileLock> lock;
  std::string error;
  const auto status = dazzle_updater::TryAcquireFileLock(lock_path, exclusive, &lock, &error);
  if (status != dazzle_updater::FileLockStatus::kAcquired) {
    std::fprintf(stderr, "lock failed: %s\n", error.c_str());
    return status == dazzle_updater::FileLockStatus::kBusy ? 10 : 11;
  }

  if (argc >= 4) {
    std::ofstream out(std::filesystem::u8path(argv[3]), std::ios::binary | std::ios::trunc);
    out << "orphaned partial bytes";
    out.flush();
  }

  std::printf("LOCKED\n");
  std::fflush(stdout);

  // Hold the lock until parent closes stdin or kills this process.
  std::string ignored;
  std::getline(std::cin, ignored);
  return 0;
}
