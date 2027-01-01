#include "test_support.h"
#include "../src/foundation/updater_ui_preferences.h"

#import <Foundation/Foundation.h>

namespace {

// These old names are fixtures for the preference-key migration.
NSArray<NSString*>* PreferenceKeys() {
  return @[@"DazzleAutomaticChecks", @"DazzleAutomaticDownloads", @"DazzleSkippedVersion",
           @"DazzleUpdaterAutomaticChecks", @"DazzleUpdaterAutomaticDownloads",
           @"DazzleUpdaterSkippedVersion", @"DazzleUpdaterCheckInterval",
           @"DazzleUpdaterLastCheckTime", @"DazzleUpdaterConsecutiveCheckFailures",
           @"DazzleUpdaterNextRetryTime", @"DazzleUpdaterSnoozeUntil",
           @"DazzleUpdaterSnoozedVersion"];
}

// The test executable has its own defaults domain. Restore any values from an
// earlier run, and leave unrelated preferences untouched.
class ScopedPreferences {
 public:
  ScopedPreferences() : defaults([NSUserDefaults standardUserDefaults]),
                        saved([[NSMutableDictionary alloc] init]) {
    for (NSString* key in PreferenceKeys()) {
      id value = [defaults objectForKey:key];
      if (value != nil) [saved setObject:value forKey:key];
      [defaults removeObjectForKey:key];
    }
  }
  ~ScopedPreferences() {
    for (NSString* key in PreferenceKeys()) {
      [defaults removeObjectForKey:key];
      id value = [saved objectForKey:key];
      if (value != nil) [defaults setObject:value forKey:key];
    }
    [saved release];
  }

  NSUserDefaults* defaults;
  NSMutableDictionary* saved;
};

}  // namespace

DAZZLE_TEST(macos_preferences_migrate_existing_values) {
  @autoreleasepool {
    ScopedPreferences scope;
    [scope.defaults setBool:NO forKey:@"DazzleAutomaticChecks"];
    [scope.defaults setBool:YES forKey:@"DazzleAutomaticDownloads"];
    [scope.defaults setObject:@"2.0.0" forKey:@"DazzleSkippedVersion"];

    const auto preferences = dazzle_updater::GetUiPreferencesStore().Read();
    EXPECT_TRUE(preferences.automatic_checks_answered);
    EXPECT_FALSE(preferences.automatic_checks);
    EXPECT_TRUE(preferences.automatic_downloads);
    EXPECT_EQ(preferences.skipped_version, "2.0.0");
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterAutomaticChecks"] != nil);
    EXPECT_TRUE([scope.defaults boolForKey:@"DazzleUpdaterAutomaticDownloads"]);
    EXPECT_TRUE([[scope.defaults stringForKey:@"DazzleUpdaterSkippedVersion"] isEqualToString:@"2.0.0"]);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleAutomaticChecks"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleAutomaticDownloads"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleSkippedVersion"] == nil);
  }
}

DAZZLE_TEST(macos_preferences_new_values_override_legacy_values) {
  @autoreleasepool {
    ScopedPreferences scope;
    [scope.defaults setBool:YES forKey:@"DazzleAutomaticChecks"];
    [scope.defaults setBool:YES forKey:@"DazzleAutomaticDownloads"];
    [scope.defaults setObject:@"2.0.0" forKey:@"DazzleSkippedVersion"];
    [scope.defaults setBool:NO forKey:@"DazzleUpdaterAutomaticChecks"];
    [scope.defaults setBool:NO forKey:@"DazzleUpdaterAutomaticDownloads"];
    [scope.defaults setObject:@"3.0.0" forKey:@"DazzleUpdaterSkippedVersion"];

    const auto preferences = dazzle_updater::GetUiPreferencesStore().Read();
    EXPECT_TRUE(preferences.automatic_checks_answered);
    EXPECT_FALSE(preferences.automatic_checks);
    EXPECT_FALSE(preferences.automatic_downloads);
    EXPECT_EQ(preferences.skipped_version, "3.0.0");
  }
}

DAZZLE_TEST(macos_preferences_write_before_read_does_not_restore_cleared_values) {
  @autoreleasepool {
    ScopedPreferences scope;
    [scope.defaults setBool:YES forKey:@"DazzleAutomaticChecks"];
    [scope.defaults setBool:YES forKey:@"DazzleAutomaticDownloads"];
    [scope.defaults setObject:@"2.0.0" forKey:@"DazzleSkippedVersion"];

    auto& store = dazzle_updater::GetUiPreferencesStore();
    store.Write({});
    const auto preferences = store.Read();
    EXPECT_FALSE(preferences.automatic_checks_answered);
    EXPECT_FALSE(preferences.automatic_downloads);
    EXPECT_TRUE(preferences.skipped_version.empty());
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleAutomaticChecks"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleAutomaticDownloads"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleSkippedVersion"] == nil);
  }
}

DAZZLE_TEST(macos_preferences_scheduling_fields_round_trip_and_reset) {
  @autoreleasepool {
    ScopedPreferences scope;
    auto& store = dazzle_updater::GetUiPreferencesStore();

    dazzle_updater::UiPreferences written;
    written.automatic_checks_answered = true;
    written.automatic_checks = true;
    written.automatic_downloads = false;
    written.skipped_version = "1.4.0";
    written.check_interval_seconds = 7200;
    written.last_check_time = 1700001234;
    written.consecutive_check_failures = 3;
    written.next_retry_time = 1700002434;
    written.snooze_until = 1700008434;
    written.snoozed_version = "1.5.0";
    store.Write(written);

    const auto read_back = store.Read();
    EXPECT_TRUE(read_back.automatic_checks_answered);
    EXPECT_TRUE(read_back.automatic_checks);
    EXPECT_FALSE(read_back.automatic_downloads);
    EXPECT_EQ(read_back.skipped_version, "1.4.0");
    EXPECT_EQ(read_back.check_interval_seconds, 7200);
    EXPECT_EQ(read_back.last_check_time, 1700001234);
    EXPECT_EQ(read_back.consecutive_check_failures, 3);
    EXPECT_EQ(read_back.next_retry_time, 1700002434);
    EXPECT_EQ(read_back.snooze_until, 1700008434);
    EXPECT_EQ(read_back.snoozed_version, "1.5.0");

    // Reset clears all scheduling keys cleanly.
    store.Write({});
    const auto cleared = store.Read();
    EXPECT_FALSE(cleared.automatic_checks_answered);
    EXPECT_EQ(cleared.check_interval_seconds, 0);
    EXPECT_EQ(cleared.last_check_time, 0);
    EXPECT_EQ(cleared.consecutive_check_failures, 0);
    EXPECT_EQ(cleared.next_retry_time, 0);
    EXPECT_EQ(cleared.snooze_until, 0);
    EXPECT_TRUE(cleared.snoozed_version.empty());
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterCheckInterval"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterLastCheckTime"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterConsecutiveCheckFailures"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterNextRetryTime"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterSnoozeUntil"] == nil);
    EXPECT_TRUE([scope.defaults objectForKey:@"DazzleUpdaterSnoozedVersion"] == nil);
  }
}
