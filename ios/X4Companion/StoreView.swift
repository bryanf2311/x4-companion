import SwiftUI

struct StoreTab: View {
    @ObservedObject var state: AppState
    @ObservedObject var ble: BLEClient

    var body: some View {
        NavigationView {
            Form {
                if let error = state.storeError {
                    Section {
                        Text(error).font(.footnote).foregroundStyle(.red)
                    }
                }
                firmwareSection
                if !ble.isReady {
                    Section {
                        Text("Connect to the X4 on the Device tab to send apps over Bluetooth. No Wi-Fi is needed on the X4.")
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                }
                Section("Apps") {
                    if let apps = state.storeIndex?.apps {
                        ForEach(apps) { app in
                            row(app)
                        }
                    } else {
                        Text("Set the store URL in Settings, then pull to refresh.")
                            .foregroundStyle(.secondary)
                    }
                }
                if !otherApps.isEmpty {
                    Section("Also on the X4") {
                        ForEach(otherApps) { app in
                            VStack(alignment: .leading, spacing: 6) {
                                Text("\(app.name) \(app.version)")
                                installedButtons(app.id)
                            }
                        }
                    }
                }
            }
            .navigationTitle("Store")
            .toolbar {
                Button("Refresh") {
                    Task { await state.refreshStore() }
                }
            }
            .refreshable { await state.refreshStore() }
            .task { await state.refreshStore() }
        }
    }

    private var otherApps: [InstalledApp] {
        let listed = Set(state.storeIndex?.apps.map { $0.id } ?? [])
        return state.installed.filter { !listed.contains($0.id) }
    }

    private var firmwareSection: some View {
        Section("Firmware") {
            LabeledContent("On the X4", value: ble.hello?.fw ?? "unknown")
            if let firmware = state.storeIndex?.firmware {
                LabeledContent("In the store", value: firmware.version)
                if let notes = firmware.notes, !notes.isEmpty {
                    Text(notes).font(.footnote)
                }
            }
            Button("Open update screen on X4") {
                Task { await state.updateFirmware() }
            }
            .disabled(!ble.isReady)
        }
    }

    private func row(_ app: StoreApp) -> some View {
        let current = state.installed.first { $0.id == app.id }
        return VStack(alignment: .leading, spacing: 6) {
            Text("\(app.name) \(app.version)").font(.headline)
            if let description = app.description {
                Text(description).font(.footnote).foregroundStyle(.secondary)
            }
            if let current {
                Text("Installed: \(current.version)").font(.caption)
            }
            if state.installingID == app.id {
                ProgressView(value: state.installProgress)
            } else if current?.version != app.version {
                Button(current == nil ? "Send to X4" : "Update on X4") {
                    Task { await state.install(app) }
                }
                .buttonStyle(.borderedProminent)
                .disabled(!ble.isReady || state.installingID != nil)
            }
            if current != nil {
                installedButtons(app.id)
            }
        }
    }

    private func installedButtons(_ id: String) -> some View {
        HStack {
            Button("Open") {
                Task { await state.runApp(id: id) }
            }
            Button("Uninstall", role: .destructive) {
                Task { await state.uninstall(id: id) }
            }
        }
        .buttonStyle(.bordered)
        .disabled(!ble.isReady)
    }
}
