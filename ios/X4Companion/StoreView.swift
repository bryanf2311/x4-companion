import SwiftUI

struct StoreTab: View {
    @EnvironmentObject private var state: AppState

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 10) {
                    if let error = state.storeError {
                        Text(error).font(.subheadline).foregroundStyle(Theme.bad).card()
                    }
                    if let apps = state.storeIndex?.apps {
                        if apps.isEmpty {
                            Text("The store has no apps yet.").foregroundStyle(Theme.muted).card()
                        }
                        ForEach(apps) { app in
                            NavigationLink(value: Route.app(app.id)) { row(app) }.buttonStyle(.plain)
                        }
                    } else if state.storeError == nil {
                        ProgressView().padding(.top, 60)
                    }
                }
                .padding(.horizontal, 20)
                .padding(.vertical, 12)
            }
            .page()
            .navigationTitle("Store")
            .refreshable { await state.refreshStore() }
            .routes(state)
        }
    }

    private func row(_ app: StoreApp) -> some View {
        let current = state.installedApp(app.id)
        let detail: String
        if let current {
            detail = current.version == app.version ? "Installed" : "Update to \(app.version)"
        } else {
            detail = app.description ?? "Version \(app.version)"
        }
        return AppRow(name: app.name, detail: detail, icon: state.details[app.id]?.icon,
                      attention: current != nil && current?.version != app.version)
    }
}
