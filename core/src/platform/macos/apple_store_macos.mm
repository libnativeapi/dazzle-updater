#include "../../foundation/apple_store.h"

#import <Foundation/Foundation.h>
#import <Security/Security.h>

namespace dazzle_updater {
namespace {

bool Matches(SecCodeRef code, CFStringRef expression) {
  SecRequirementRef requirement = nullptr;
  if (SecRequirementCreateWithString(expression, kSecCSDefaultFlags, &requirement) != errSecSuccess) {
    return false;
  }
  const OSStatus status = SecCodeCheckValidity(code, kSecCSDefaultFlags, requirement);
  CFRelease(requirement);
  return status == errSecSuccess;
}

}  // namespace

AppleStoreEvidence ReadAppleStoreEvidence() {
  @autoreleasepool {
    NSString* bundle = NSBundle.mainBundle.bundleIdentifier;
    SecCodeRef code = nullptr;
    if (bundle.length == 0 || SecCodeCopySelf(kSecCSDefaultFlags, &code) != errSecSuccess) {
      return {};
    }
    // Check the running host, not the updater dylib or a receipt at a supplied path.
    // Apple TN3127 (Mac App Store) and WWDR CPS 4.11.16 (TestFlight Distribution).
    const bool store = Matches(
        code, CFSTR("anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.9]"));
    const bool beta = Matches(
        code, CFSTR("anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.25.1]"));
    CFDictionaryRef info = nullptr;
    if (store == beta ||
        SecCodeCopySigningInformation(code, kSecCSDefaultFlags, &info) != errSecSuccess) {
      CFRelease(code);
      return {};
    }
    CFRelease(code);
    NSString* identifier = [(NSDictionary*)info objectForKey:(NSString*)kSecCodeInfoIdentifier];
    AppleStoreEvidence evidence;
    if ([identifier isKindOfClass:NSString.class] && identifier.UTF8String && bundle.UTF8String) {
      evidence = {bundle.UTF8String, identifier.UTF8String, store, beta};
    }
    CFRelease(info);
    return evidence;
  }
}

}  // namespace dazzle_updater
