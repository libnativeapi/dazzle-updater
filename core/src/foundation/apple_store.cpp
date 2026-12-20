#include "apple_store.h"

#include <future>
#include <mutex>

namespace dazzle_updater {
namespace {

struct Resolution {
  std::mutex mutex;
  std::string cached;
  std::shared_future<std::string> pending;
};

Resolution& State() {
  static Resolution state;
  return state;
}

std::string Detect() {
  const AppleStoreEvidence evidence = ReadAppleStoreEvidence();
  if (evidence.bundle_id.empty() || evidence.bundle_id != evidence.signing_id ||
      evidence.app_store == evidence.test_flight) {
    return {};
  }
  return evidence.app_store ? "appstore" : "testflight";
}

}  // namespace

std::string CachedAppleStore() {
  auto& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  return state.cached;
}

std::string ResolveAppleStore() {
  auto& state = State();
  std::unique_lock<std::mutex> lock(state.mutex);
  if (!state.cached.empty()) {
    return state.cached;
  }
  if (state.pending.valid()) {
    // Keep this attempt's result even if a retry starts before we wake up.
    auto pending = state.pending;
    lock.unlock();
    return pending.get();
  }

  std::promise<std::string> result;
  state.pending = result.get_future().share();
  lock.unlock();
  std::string detected;
  try {
    detected = Detect();
  } catch (...) {
    // Failed verification is retryable. Release every waiter on this attempt.
  }
  lock.lock();
  state.cached = detected;
  result.set_value(detected);
  state.pending = {};
  return detected;
}

}  // namespace dazzle_updater
