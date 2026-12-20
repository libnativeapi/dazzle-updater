import DazzleUpdater
import SwiftUI

// Supply both trusted store destinations in Info.plist for the same binary.
// The UI worker verifies the actual distribution before contacting the index.
@main
struct StoreExample: App {
    init() {
        let info = Bundle.main.infoDictionary ?? [:]
        let source = ReleaseIndexSource.shared
        source.url = info["StoreExampleIndex"] as? String
        source.acceptLanguage = Bundle.main.preferredLocalizations.first

        let updater = Updater.shared
        updater.channel = info["StoreExampleChannel"] as? String ?? "stable"
        updater.distribution = info["StoreExampleDistribution"] as? String ?? "apple-auto"
        updater.storeAppID = info["StoreExampleAppID"] as? String
        updater.testFlightInviteCode = info["StoreExampleTestFlightCode"] as? String
        // Comparing builds is optional and affects only TestFlight releases.
        if (updater.distribution == "testflight" || updater.distribution == "apple-auto"),
           let version = info["CFBundleShortVersionString"] as? String,
           let build = info["CFBundleVersion"] as? String {
            updater.currentVersion = "\(version)+\(build)"
            updater.isTestFlightBuildComparisonEnabled = true
        }
    }

    var body: some Scene {
        Window("Store Example", id: "main") {
            Button("Check for Updates…") {
                _ = UpdaterUI.shared.checkForUpdates()
            }
            .padding(40)
            .onAppear {
                _ = UpdaterUI.shared.checkForUpdatesInBackground()
            }
        }
        .windowResizability(.contentSize)
    }
}
