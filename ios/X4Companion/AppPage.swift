import SwiftUI

/// Everything about one app: install, open, its settings, uninstall.
struct AppPage: View {
    let id: String
    @ObservedObject var ble: BLEClient
    @EnvironmentObject private var state: AppState
    @Environment(\.dismiss) private var dismiss
    @State private var confirmUninstall = false

    private var installed: InstalledApp? { state.installedApp(id) }
    private var offered: StoreApp? { state.storeApp(id) }

    var body: some View {
        ScrollView {
            VStack(spacing: 28) {
                header
                actions
                if !state.settings(for: id).isEmpty {
                    AppSettingsForm(appID: id, fields: state.settings(for: id))
                }
                about
                if installed != nil {
                    Button("Uninstall") { confirmUninstall = true }
                        .buttonStyle(OutlineButtonStyle(tint: Theme.bad))
                        .disabled(!ble.isReady)
                }
            }
            .padding(.horizontal, 20)
            .padding(.vertical, 12)
        }
        .scrollDismissesKeyboard(.interactively)
        .page()
        .navigationTitle(state.appName(id))
        .navigationBarTitleDisplayMode(.inline)
        .confirmationDialog("Uninstall \(state.appName(id))?", isPresented: $confirmUninstall,
                            titleVisibility: .visible) {
            Button("Uninstall", role: .destructive) {
                Task {
                    await state.uninstall(id: id)
                    if installed == nil && offered == nil { dismiss() }
                }
            }
        } message: {
            Text("This removes it from the X4 and deletes its settings from this iPhone.")
        }
    }

    private var header: some View {
        HStack(spacing: 18) {
            AppIcon(name: state.appName(id), icon: state.details[id]?.icon, size: 88)
            VStack(alignment: .leading, spacing: 5) {
                Text(state.appName(id)).font(.title2.weight(.bold)).foregroundStyle(Theme.ink)
                Text(versionText).font(.subheadline).foregroundStyle(Theme.muted)
            }
            Spacer(minLength: 0)
        }
    }

    private var versionText: String {
        if let installed { return "Version \(installed.version) on the X4" }
        if let offered { return "Version \(offered.version)" }
        return "Not installed"
    }

    @ViewBuilder private var actions: some View {
        VStack(spacing: 12) {
            if state.installingID == id {
                TransferBar(label: "Sending to the X4", value: state.installProgress).card()
            } else {
                if let offered, installed?.version != offered.version {
                    Button(installed == nil ? "Install on the X4" : "Update to \(offered.version)") {
                        Task { await state.install(offered) }
                    }
                    .buttonStyle(InkButtonStyle())
                    .disabled(!ble.isReady || state.installingID != nil)
                }
                if installed != nil {
                    if installed?.version == offered?.version || offered == nil {
                        Button("Open on the X4", action: open).buttonStyle(InkButtonStyle()).disabled(!ble.isReady)
                    } else {
                        Button("Open on the X4", action: open).buttonStyle(OutlineButtonStyle()).disabled(!ble.isReady)
                    }
                }
            }
            if !ble.isReady {
                Text("The X4 is not connected. Connect it on the Home tab.")
                    .font(.footnote).foregroundStyle(Theme.muted)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
        }
    }

    private func open() {
        Task { await state.runApp(id: id) }
    }

    @ViewBuilder private var about: some View {
        let text = offered?.description ?? state.details[id]?.manifest.description
        let uses = (state.details[id]?.manifest.permissions ?? []).compactMap(Self.permission)
        if text != nil || !uses.isEmpty {
            VStack(spacing: 14) {
                SectionTitle("About")
                VStack(alignment: .leading, spacing: 14) {
                    if let text { Text(text).foregroundStyle(Theme.ink) }
                    ForEach(uses, id: \.text) { use in
                        Label(use.text, systemImage: use.symbol)
                            .font(.subheadline).foregroundStyle(Theme.muted)
                    }
                }
                .card()
            }
        }
    }

    private struct Use {
        let text: String
        let symbol: String
    }

    private static func permission(_ name: String) -> Use? {
        switch name {
        case "net": return Use(text: "Uses the internet", symbol: "globe")
        case "phone": return Use(text: "Works with this iPhone nearby", symbol: "iphone")
        case "storage": return Use(text: "Saves its own data", symbol: "internaldrive")
        case "books": return Use(text: "Can add books to the X4", symbol: "book")
        default: return nil
        }
    }
}

/// The settings an app declares. Values stay in this iPhone's Keychain.
struct AppSettingsForm: View {
    let appID: String
    let fields: [AppSecret]
    @EnvironmentObject private var state: AppState
    @State private var values: [String: String] = [:]
    @State private var saved: [String: String] = [:]
    @State private var message: String?
    @State private var failed = false

    var body: some View {
        VStack(spacing: 14) {
            SectionTitle("Settings")
            VStack(alignment: .leading, spacing: 20) {
                ForEach(fields) { field in
                    VStack(alignment: .leading, spacing: 8) {
                        Text(field.label).font(.subheadline.weight(.semibold)).foregroundStyle(Theme.ink)
                        input(field)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .padding(.horizontal, 14)
                            .frame(minHeight: 48)
                            .background(Theme.paper, in: RoundedRectangle(cornerRadius: 12, style: .continuous))
                        if let help = field.help {
                            Text(Self.linked(help)).font(.footnote).foregroundStyle(Theme.muted).tint(Theme.cobalt)
                        }
                    }
                }
                Button("Save settings", action: save)
                    .buttonStyle(InkButtonStyle())
                    .disabled(!changed)
                Text(message ?? "Kept in this iPhone's Keychain and never sent to the X4.")
                    .font(.footnote)
                    .foregroundStyle(failed ? Theme.bad : (message == nil ? Theme.muted : Theme.good))
            }
            .card()
        }
        .onAppear(perform: load)
        .onChange(of: fields.map { $0.key }) { _ in load() }
    }

    @ViewBuilder private func input(_ field: AppSecret) -> some View {
        if field.visible == true {
            TextField("Not set", text: binding(field.key))
        } else {
            SecureField("Not set", text: binding(field.key))
        }
    }

    private var changed: Bool {
        fields.contains { (values[$0.key] ?? "") != (saved[$0.key] ?? "") }
    }

    private func binding(_ key: String) -> Binding<String> {
        Binding(get: { values[key] ?? "" }, set: { value in
            guard value != values[key] ?? "" else { return }
            values[key] = value
            message = nil
            failed = false
        })
    }

    private func load() {
        for field in fields where saved[field.key] == nil {
            let value = AppSecrets.get(app: appID, key: field.key) ?? ""
            saved[field.key] = value
            values[field.key] = value
        }
    }

    /// An empty field removes its value.
    private func save() {
        var problems: [String] = []
        for field in fields {
            let value = (values[field.key] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            values[field.key] = value
            guard value != saved[field.key] ?? "" else { continue }
            if AppSecrets.set(app: appID, key: field.key, value: value) {
                saved[field.key] = value
            } else {
                problems.append(field.label)
            }
        }
        failed = !problems.isEmpty
        message = failed ? "Could not save \(problems.joined(separator: ", ")). Try again." : "Settings saved."
        state.objectWillChange.send()  // "Needs setup" depends on the Keychain
    }

    /// Makes a help text that is a web address tappable.
    private static func linked(_ help: String) -> AttributedString {
        var text = AttributedString(help)
        let address = help.contains("://") ? help : "https://" + help
        if !help.contains(" "), help.contains("."), let url = URL(string: address) { text.link = url }
        return text
    }
}
