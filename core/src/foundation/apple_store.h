#pragma once

#include <string>

namespace dazzle_updater {

// Installation evidence for the running process. The platform MUST verify the
// signature against the corresponding Apple distribution requirement before
// setting either flag. Sandbox receipts and build configuration are not evidence.
struct AppleStoreEvidence {
  std::string bundle_id;
  std::string signing_id;
  bool app_store = false;
  bool test_flight = false;
};

AppleStoreEvidence ReadAppleStoreEvidence();

// Only these two concrete distributions may leave the resolver. An empty result
// means that this caller could not establish the installation source.
std::string ResolveAppleStore();
std::string CachedAppleStore();

}  // namespace dazzle_updater
