// Linked into the Swift test executable before the static archive. The production
// library has no setter or environment override for its code-signature checks.
#include "../../../../core/src/foundation/apple_store.h"
#include "../../../../core/src/store_target.h"

#include <atomic>
#include <chrono>
#include <thread>

namespace {
std::atomic<int> reads{0};
std::string opened;
bool beta = false;
}  // namespace

extern "C" void configureFixture(bool test_flight) {
  beta = test_flight;
  dazzle_updater::SetExternalUrlOpenerForTesting(
      [](const std::string& url, std::string*, std::string*) {
        opened = url;
        return true;
      });
}

extern "C" int evidenceReads() { return reads.load(); }
extern "C" const char* openedURL() { return opened.c_str(); }

namespace dazzle_updater {
AppleStoreEvidence ReadAppleStoreEvidence() {
  switch (++reads) {
    case 1:  // A sandbox or Xcode build lacks an Apple distribution signature.
      return {"example.app", "example.app", false, false};
    case 2:
      return {"example.app", "another.app", !beta, beta};
    case 3:
      return {"example.app", "example.app", true, true};
    case 4:
      // Keep the verifier busy while the other callers join it.
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      return {"example.app", "example.app", !beta, beta};
    default:
      return {};
  }
}
}  // namespace dazzle_updater
