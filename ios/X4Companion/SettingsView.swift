import SwiftUI

struct SettingsTab: View {
    @EnvironmentObject private var state: AppState
    @ObservedObject var ble: BLEClient
    @AppStorage(StoreClient.urlKey) private var storeURL = ""
    @State private var confirmForget = false

    var body: some View {
        NavigationStack {
            Form {
                Section("X4 Pro") {
                    LabeledContent("Connection", value: ble.status)
                    if let problem = ble.problem {
                        Text(problem).font(.footnote).foregroundStyle(Theme.bad)
                    }
                    if let hello = ble.hello {
                        LabeledContent("Firmware", value: hello.fw)
                        LabeledContent("Wi-Fi", value: hello.wifi.isEmpty ? "Not set" : hello.wifi)
                    }
                    if !ble.isReady {
                        Button("Connect") { ble.connect() }
                    }
                    if ble.isReady || ble.autoReconnect {
                        Button("Disconnect") { ble.disconnect() }
                    }
                    if ble.isPaired {
                        Button("Forget this X4", role: .destructive) { confirmForget = true }
                    }
                }
                Section {
                    TextField("https://your-store", text: $storeURL)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .submitLabel(.done)
                        .onSubmit { Task { await state.refreshStore() } }
                } header: {
                    Text("Store address")
                } footer: {
                    Text("Each app's own settings are on its page. Wi-Fi is set on the X4.")
                }
                Section {
                    NavigationLink("Activity") { ActivityPage() }
                    LabeledContent("App version", value: Self.version)
                }
            }
            .scrollContentBackground(.hidden)
            .background(Theme.paper.ignoresSafeArea())
            .navigationTitle("Settings")
            .confirmationDialog("Forget this X4?", isPresented: $confirmForget, titleVisibility: .visible) {
                Button("Forget", role: .destructive) { ble.forget() }
            } message: {
                Text("The iPhone stops connecting to it until you tap Connect.")
            }
        }
    }

    private static var version: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "?"
    }
}

/// What happened between the iPhone and the X4, newest first.
struct ActivityPage: View {
    @EnvironmentObject private var state: AppState

    var body: some View {
        List {
            if state.log.isEmpty {
                Text("Nothing yet.").foregroundStyle(Theme.muted)
            }
            ForEach(state.log) { entry in
                Text(entry.text).font(.caption.monospaced()).textSelection(.enabled)
            }
        }
        .scrollContentBackground(.hidden)
        .background(Theme.paper.ignoresSafeArea())
        .navigationTitle("Activity")
        .navigationBarTitleDisplayMode(.inline)
    }
}
