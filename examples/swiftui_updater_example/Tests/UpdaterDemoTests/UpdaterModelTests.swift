import DazzleUpdater
import SwiftUI
import Testing
@testable import UpdaterDemo

@MainActor
private final class StubUI: UpdaterUIClient {
    var isVisible = false
    var available = true
    var configurations: [Configuration] = []
    var checks: [Bool] = []
    var accents: [String?] = []
    var resets = 0
    func configure(_ configuration: Configuration) { configurations.append(configuration) }
    func setAccentColor(_ hex: String?) { accents.append(hex) }
    func check(background: Bool) -> Bool {
        checks.append(background)
        isVisible = available && !background
        return available
    }
    func resetPreferences() { resets += 1 }
}

@MainActor
struct UpdaterModelTests {
    private let configuration = Configuration(feed: "https://example.com/releases.json", version: "1.0.0", publicKey: "key")

    @Test func foregroundUsesNativeUI() {
        let client = StubUI()
        let model = UpdaterModel(configuration: configuration, client: client)
        model.check()
        #expect(client.configurations == [configuration])
        #expect(client.checks == [false] && model.isVisible)
        model.edit(\.publicKey, "changed")
        model.check()
        #expect(model.configuration == configuration)
        #expect(client.configurations.count == 1)
        #expect(client.checks == [false, false])
    }

    @Test func backgroundUsesNativePermissionFlow() {
        let client = StubUI()
        let model = UpdaterModel(configuration: configuration, client: client)
        model.check(background: true)
        #expect(client.checks == [true])
        #expect(client.configurations == [configuration])
    }

    @Test func liveAccentChangesLeaveTheOpenCheckAlone() {
        let client = StubUI()
        let model = UpdaterModel(configuration: configuration, client: client)
        #expect(model.configuration.accentHex == nil)
        model.setAccentColor(Color(.sRGB, red: 0, green: 0.5, blue: 1))
        model.check()
        #expect(client.configurations.last?.accentHex == "#0080FF")

        let status = model.status
        model.setAccentColor(Color(.sRGB, red: 1, green: 0, blue: 0))
        #expect(model.configuration.accentHex == "#FF0000")
        model.setAccentColor(nil)
        #expect(client.accents == ["#0080FF", "#FF0000", nil])
        #expect(model.configuration.accentHex == nil)
        #expect(model.isVisible && model.status == status)
        #expect(client.checks == [false] && client.configurations.count == 1)
        client.isVisible = false
        model.refresh()
        model.check(background: true)
        #expect(client.configurations.map(\.accentHex) == ["#0080FF", nil])
    }

    @Test func grayscaleAccentUsesAllThreeChannels() {
        var config = configuration
        config.accentColor = Color(.sRGB, white: 0.25)
        #expect(config.accentHex == "#404040")
    }

    @Test func nativeClientAppliesAndClearsThePreviewColor() {
        let client = NativeUpdaterUIClient()
        let ui = UpdaterUI.shared
        let previous = ui.accentColor
        defer { ui.accentColor = previous }
        var config = configuration
        config.accentColor = Color(.sRGB, red: 1, green: 0.2, blue: 0)
        client.configure(config)
        #expect(ui.appName == "SwiftUIUpdaterExample")
        #expect(ui.accentColor == "#FF3300")
        let model = UpdaterModel(configuration: config, client: client)
        model.setAccentColor(Color(.sRGB, red: 0, green: 1, blue: 0))
        #expect(ui.accentColor == "#00FF00")
        model.setAccentColor(nil)
        #expect(ui.accentColor == nil)
    }

    @Test func closedWindowAllowsConfigurationAndReset() {
        let client = StubUI()
        let model = UpdaterModel(configuration: configuration, client: client)
        model.check()
        model.resetPreferences()
        #expect(client.resets == 0)
        client.isVisible = false
        model.refresh()
        model.edit(\.version, "2.0.0")
        model.resetPreferences()
        #expect(!model.isVisible && model.configuration.version == "2.0.0")
        #expect(client.resets == 1)
    }

    @Test func unavailableUIIsReported() {
        let client = StubUI()
        client.available = false
        let model = UpdaterModel(configuration: configuration, client: client)
        model.check()
        #expect(!model.isVisible)
        #expect(model.status.contains("unavailable"))
    }
}
