import SwiftUI

struct HomeTab: View {
    @EnvironmentObject private var state: AppState
    @ObservedObject var ble: BLEClient
    let openStore: () -> Void

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 28) {
                    device
                    if let update = state.firmwareUpdate { updateCard(update) }
                    dashboard
                    apps
                }
                .padding(.horizontal, 20)
                .padding(.vertical, 12)
            }
            .page()
            .navigationTitle("X4 Pro")
            .refreshable { await state.refreshStore() }
            .routes(state)
        }
    }

    // MARK: - Device

    private var device: some View {
        HStack(alignment: .center, spacing: 22) {
            DeviceFigure(ble: ble)
            VStack(alignment: .leading, spacing: 14) {
                ConnectionLabel(ble: ble)
                if let hello = ble.hello {
                    VStack(alignment: .leading, spacing: 8) {
                        fact("Battery", hello.batt >= 0 ? "\(hello.batt)%" : "Unknown")
                        fact("Firmware", hello.fw)
                        fact("Books", hello.sd ? "\(hello.books)" : "No SD card")
                    }
                } else {
                    Text(hint).font(.subheadline).foregroundStyle(Theme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if !ble.isReady {
                    Button("Connect") { ble.connect() }
                        .buttonStyle(InkButtonStyle())
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .card(padding: 20)
    }

    private var hint: String {
        if let problem = ble.problem { return problem }
        if ble.isReady { return "The X4 is busy. This takes a moment." }
        return ble.autoReconnect ? "It connects by itself when the X4 wakes up." : "Wake the X4, then tap Connect."
    }

    private func fact(_ label: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 1) {
            Text(label).font(.caption).foregroundStyle(Theme.muted)
            Text(value).font(.body.weight(.semibold)).monospacedDigit().foregroundStyle(Theme.ink)
        }
        .accessibilityElement(children: .combine)
    }

    // MARK: - Dashboard

    private var dashboard: some View {
        NavigationLink(value: Route.dashboard) {
            HStack(spacing: 14) {
                RoundedRectangle(cornerRadius: 12, style: .continuous)
                    .fill(Theme.panelInk)
                    .frame(width: 52, height: 52)
                    .overlay(Image(systemName: "sun.max").font(.title3.weight(.semibold)).foregroundStyle(Theme.panel))
                VStack(alignment: .leading, spacing: 3) {
                    Text("Dashboard").font(.body.weight(.semibold)).foregroundStyle(Theme.ink)
                    Text("Morning brief and weather").font(.subheadline).foregroundStyle(Theme.muted)
                }
                Spacer(minLength: 8)
                Image(systemName: "chevron.right").font(.footnote.weight(.semibold)).foregroundStyle(Theme.muted)
                    .accessibilityHidden(true)
            }
            .contentShape(Rectangle())
            .card(padding: 12)
        }
        .buttonStyle(.plain)
    }

    // MARK: - Update

    private func updateCard(_ update: StoreFirmware) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Firmware \(update.version) is ready").font(.headline).foregroundStyle(Theme.ink)
            if let notes = update.notes, !notes.isEmpty {
                Text(notes).font(.subheadline).foregroundStyle(Theme.muted)
            }
            Button("Open update on the X4") { Task { await state.updateFirmware() } }
                .buttonStyle(OutlineButtonStyle())
                .disabled(!ble.isReady)
        }
        .card()
    }

    // MARK: - Apps

    private var apps: some View {
        VStack(spacing: 14) {
            SectionTitle("Your apps")
            if state.installed.isEmpty {
                VStack(alignment: .leading, spacing: 14) {
                    Text("Apps you install show up here. Each one has its own page with its settings.")
                        .font(.subheadline).foregroundStyle(Theme.muted)
                    Button("Browse the store", action: openStore).buttonStyle(OutlineButtonStyle())
                }
                .card()
            } else {
                VStack(spacing: 10) {
                    ForEach(state.installed) { app in
                        NavigationLink(value: Route.app(app.id)) {
                            AppRow(name: app.name, detail: detail(app), icon: state.details[app.id]?.icon,
                                   attention: state.needsSetup(app.id))
                        }
                        .buttonStyle(.plain)
                    }
                }
            }
        }
    }

    private func detail(_ app: InstalledApp) -> String {
        if state.needsSetup(app.id) { return "Needs setup" }
        if let latest = state.storeApp(app.id)?.version, latest != app.version { return "Update to \(latest)" }
        return "Version \(app.version)"
    }
}

struct ConnectionLabel: View {
    @ObservedObject var ble: BLEClient

    var body: some View {
        HStack(spacing: 8) {
            Circle().fill(ble.hello != nil ? Theme.good : Theme.muted).frame(width: 9, height: 9)
            Text(text).font(.headline).foregroundStyle(Theme.ink)
        }
        .accessibilityElement(children: .combine)
    }

    private var text: String {
        if ble.hello != nil { return "Connected" }
        if ble.isReady { return "Connecting…" }
        return ble.autoReconnect ? "Looking for the X4" : ble.status
    }
}

/// One app in a list.
struct AppRow: View {
    let name: String
    let detail: String
    let icon: UIImage?
    var attention = false

    var body: some View {
        HStack(spacing: 14) {
            AppIcon(name: name, icon: icon, size: 52)
            VStack(alignment: .leading, spacing: 3) {
                Text(name).font(.body.weight(.semibold)).foregroundStyle(Theme.ink)
                Text(detail).font(.subheadline).lineLimit(2)
                    .foregroundStyle(attention ? Theme.cobalt : Theme.muted)
            }
            Spacer(minLength: 8)
            Image(systemName: "chevron.right").font(.footnote.weight(.semibold)).foregroundStyle(Theme.muted)
                .accessibilityHidden(true)
        }
        .contentShape(Rectangle())
        .card(padding: 12)
    }
}

/// A small X4 whose screen lists what is on the real one.
struct DeviceFigure: View {
    @EnvironmentObject private var state: AppState
    @ObservedObject var ble: BLEClient

    private struct Row: Identifiable {
        let id: String
        let name: String
        var symbol: String?
        var icon: UIImage?
    }

    private var rows: [Row] {
        let builtIn = [Row(id: "_books", name: "Books", symbol: "book"),
                       Row(id: "_store", name: "Store", symbol: "list.bullet"),
                       Row(id: "_light", name: "Light", symbol: "sun.max")]
        return Array((builtIn + state.installed.map {
            Row(id: $0.id, name: $0.name, icon: state.details[$0.id]?.icon)
        }).prefix(6))
    }

    private var awake: Bool { ble.hello != nil }

    var body: some View {
        VStack(spacing: 0) {
            screen
                .frame(width: 118, height: 190)
                .background(Theme.panel, in: RoundedRectangle(cornerRadius: 5, style: .continuous))
                .clipShape(RoundedRectangle(cornerRadius: 5, style: .continuous))
                .padding(.top, 9)
            Capsule().fill(Color.white.opacity(0.22)).frame(width: 22, height: 3).padding(.vertical, 8)
        }
        .frame(width: 134)
        .background(Color(hex: 0x24292C), in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 14, style: .continuous)
            .strokeBorder(Color.white.opacity(0.12), lineWidth: 1))
        .animation(.easeOut(duration: 0.35), value: awake)
        .accessibilityHidden(true)
    }

    private var screen: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("X4").font(.system(size: 11, weight: .heavy))
                Spacer()
                if let batt = ble.hello?.batt, batt >= 0 {
                    Text("\(batt)%").font(.system(size: 7, weight: .medium))
                }
            }
            .padding(.bottom, 1)
            ForEach(Array(rows.enumerated()), id: \.element.id) { index, row in
                line(row, selected: index == 0)
            }
            Spacer(minLength: 0)
        }
        .foregroundStyle(Theme.panelInk)
        .padding(8)
        .opacity(awake ? 1 : 0.32)
    }

    private func line(_ row: Row, selected: Bool) -> some View {
        HStack(spacing: 5) {
            Group {
                if let symbol = row.symbol {
                    Image(systemName: symbol).font(.system(size: 8, weight: .semibold))
                } else if let icon = row.icon {
                    Image(uiImage: icon).resizable().frame(width: 12, height: 12)
                } else {
                    Text(row.name.prefix(1)).font(.system(size: 9, weight: .bold))
                }
            }
            .frame(width: 13, height: 13)
            Text(row.name).font(.system(size: 9, weight: .semibold)).lineLimit(1)
            Spacer(minLength: 0)
        }
        .padding(.horizontal, 5)
        .frame(height: 22)
        .foregroundStyle(selected ? Theme.panel : Theme.panelInk)
        .background(selected ? Theme.panelInk : .clear, in: RoundedRectangle(cornerRadius: 5, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 5, style: .continuous).strokeBorder(Theme.panelInk, lineWidth: 0.8))
    }
}
