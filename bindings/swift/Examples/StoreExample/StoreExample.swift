import DazzleUpdater
import SwiftUI

// Add this file to a macOS SwiftUI application target. Supply the three StoreExample
// Info.plist values from the build configuration, independent of the remote index.
@main
struct StoreExample: App {
    init() {
        let info = Bundle.main.infoDictionary ?? [:]
        let source = ReleaseIndexSource.shared
        source.url = info["StoreExampleIndex"] as? String
        source.acceptLanguage = Bundle.main.preferredLocalizations.first

        let updater = Updater.shared
        updater.distribution = info["StoreExampleDistribution"] as? String
        updater.storeAppID = info["StoreExampleAppID"] as? String
        if updater.distribution == "testflight",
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
