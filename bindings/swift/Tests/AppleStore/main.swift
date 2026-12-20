import Foundation

// Each simulated installation runs in a separate process, like real installations.
let distribution = CommandLine.arguments[1]
let beta = distribution == "testflight"
configureFixture(beta)
let updater = Updater.shared
let source = ReleaseIndexSource.shared
source.url = ProcessInfo.processInfo.environment["DAZZLE_STORE_TEST_URL"]!
source.acceptLanguage = "zh-Hans"
updater.currentVersion = "1.0.0+25"
updater.isTestFlightBuildComparisonEnabled = true
updater.channel = "beta"
updater.storeAppID = "6448123456"
updater.testFlightInviteCode = "AbCdEf12"
updater.storeURL = "https://apps.apple.com/app/id9999999999"
updater.distribution = "apple-auto"
precondition(updater.resolvedDistribution == nil && evidenceReads() == 0)

for attempt in 1...3 {
    precondition(!updater.checkForUpdates() && updater.errorCode == "unknown-distribution")
    precondition(updater.resolvedDistribution == nil && evidenceReads() == attempt)
    precondition(!updater.isUpdateAvailable && !updater.openUpdateStore())
}

DispatchQueue.concurrentPerform(iterations: 12) { _ in
    precondition(Updater.shared.resolveDistribution() == distribution)
}
precondition(updater.resolvedDistribution == distribution && evidenceReads() == 4)
precondition(updater.distribution == "apple-auto" && updater.channel == "beta")

// A missing host target cannot fall back to a URL or to the other store's ID.
if beta { updater.testFlightInviteCode = nil } else { updater.storeAppID = nil }
precondition(!updater.checkForUpdates() && updater.errorCode == "invalid-store-target")
updater.storeAppID = "6448123456"
updater.testFlightInviteCode = "AbCdEf12"
precondition(updater.checkForUpdates() && updater.isUpdateAvailable)
precondition(updater.updateChannel == "beta" && updater.updateDistribution == distribution)
precondition(updater.updateAction == "open-store" && updater.updateSize == 0)
precondition(updater.updateVersion == (beta ? "1.0.0+26" : "2.0"))
precondition(!updater.downloadUpdate() && !updater.installUpdate())
precondition(String(cString: openedURL()) == "")

// The confirmation belongs to the store target that produced the prompt.
updater.storeAppID = "1234567890"
updater.testFlightInviteCode = "OtherCode"
precondition(updater.updateStoreURL == (beta ? "https://testflight.apple.com/join/AbCdEf12"
                                             : "https://apps.apple.com/app/id6448123456"))
precondition(updater.openUpdateStore())
precondition(String(cString: openedURL()) == (beta ? "itms-beta://testflight.apple.com/join/AbCdEf12"
                                                    : "macappstore://apps.apple.com/app/id6448123456"))
precondition(evidenceReads() == 4)
updater.distribution = "appstore"
precondition(updater.resolveDistribution() == "appstore" && evidenceReads() == 4)
