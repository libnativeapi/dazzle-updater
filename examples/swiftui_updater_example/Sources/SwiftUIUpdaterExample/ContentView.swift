import SwiftUI
import UpdaterDemo

private enum DemoButtonStyle: ViewModifier {
    case secondary, primary, swatch

    func body(content: Content) -> some View {
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            switch self {
            case .secondary: content.buttonStyle(.glass)
            case .primary: content.buttonStyle(.glassProminent)
            case .swatch: content.buttonStyle(.glass).buttonBorderShape(.circle)
            }
        } else {
            standardStyle(content)
        }
        #else
        standardStyle(content)
        #endif
    }

    @ViewBuilder
    private func standardStyle(_ content: Content) -> some View {
        switch self {
        case .secondary: content.buttonStyle(.bordered)
        case .primary: content.buttonStyle(.borderedProminent)
        case .swatch: content.buttonStyle(.plain)
        }
    }
}

struct ContentView: View {
    @ObservedObject var model: UpdaterModel

    static let swatches: [(name: String, color: Color)] = [
        ("Blue", .blue), ("Purple", .purple), ("Pink", .pink),
        ("Orange", .orange), ("Green", .green), ("Teal", .teal),
    ]

    private func field(_ key: WritableKeyPath<Configuration, String>) -> Binding<String> {
        Binding(get: { model.configuration[keyPath: key] }, set: { model.edit(key, $0) })
    }

    private var accentPicker: some View {
        let selected = model.configuration.accentColor
        return HStack(spacing: 10) {
            ForEach(Self.swatches, id: \.name) { swatch in
                Button { model.setAccentColor(swatch.color) } label: {
                    Circle().fill(swatch.color)
                        .frame(width: 20, height: 20)
                        .overlay {
                            if selected == swatch.color {
                                Circle().stroke(swatch.color, lineWidth: 2).padding(-3)
                            }
                        }
                }
                .modifier(DemoButtonStyle.swatch)
                .help(swatch.name)
                .accessibilityLabel(swatch.name)
                .accessibilityAddTraits(selected == swatch.color ? .isSelected : [])
            }
            Divider().frame(height: 20)
            ColorPicker("Custom accent color", selection: Binding(
                get: { model.configuration.accentColor ?? Color(nsColor: .controlAccentColor) },
                set: model.setAccentColor
            ), supportsOpacity: false)
            .labelsHidden()
            .help("Choose a custom accent color")
            Text(model.configuration.accentHex ?? "System")
                .font(.system(.body, design: .monospaced))
                .foregroundStyle(.secondary)
                .textSelection(.enabled)
            Spacer()
            Button("Use system color") { model.setAccentColor(nil) }
                .modifier(DemoButtonStyle.secondary)
                .disabled(selected == nil)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack(spacing: 14) {
                Image(systemName: "arrow.down.app.fill")
                    .font(.system(size: 42)).foregroundStyle(.tint)
                VStack(alignment: .leading, spacing: 4) {
                    Text(UpdaterModel.appName).font(.largeTitle.bold())
                    Text("Native UpdaterUI example").foregroundStyle(.secondary)
                }
                Spacer()
                Text("v\(Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "1.0.0")")
                    .font(.headline.monospacedDigit()).padding(10)
                    .background(.quaternary, in: Capsule())
            }
            GroupBox("Update configuration") {
                Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 12) {
                    GridRow {
                        Text("Release index URL")
                        TextField("https://example.com/releases.json", text: field(\.feed))
                            .disabled(model.isVisible)
                    }
                    GridRow {
                        Text("Current version")
                        TextField("1.0.0", text: field(\.version))
                            .disabled(model.isVisible)
                    }
                    GridRow {
                        Text("Signing public key")
                        TextField("Base64 Ed25519 public key", text: field(\.publicKey))
                            .disabled(model.isVisible)
                            .font(.system(.body, design: .monospaced))
                    }
                    GridRow {
                        Text("Accent color")
                        accentPicker
                    }
                }
                .textFieldStyle(.roundedBorder).padding(10)
            }
            Text(model.status).foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, minHeight: 40, alignment: .leading)
            HStack {
                Button("Check in background") { model.check(background: true) }
                    .modifier(DemoButtonStyle.secondary)
                    .disabled(model.isVisible)
                Button("Reset preferences") { model.resetPreferences() }
                    .modifier(DemoButtonStyle.secondary)
                    .disabled(model.isVisible)
                Spacer()
                Button(model.isVisible ? "Show update window" : "Check for updates…") { model.check() }
                    .modifier(DemoButtonStyle.primary)
            }
        }
        .controlSize(.large)
        .tint(model.configuration.accentColor)
        .padding(24).frame(minWidth: 720, minHeight: 388)
        .task {
            while !Task.isCancelled {
                model.refresh()
                do { try await Task.sleep(for: .milliseconds(200)) } catch { return }
            }
        }
    }
}
