import SwiftUI

/// Pages that can be opened from more than one tab.
enum Route: Hashable {
    case app(String)
    case book(UUID)
    case dashboard
}

struct ContentView: View {
    @StateObject private var state = AppState.shared
    @State private var tab = Tab.home
    @Environment(\.scenePhase) private var phase

    enum Tab: Hashable { case home, store, books, settings }

    var body: some View {
        TabView(selection: $tab) {
            HomeTab(ble: state.ble, openStore: { tab = .store })
                .tabItem { Label("Home", systemImage: "rectangle.portrait") }
                .tag(Tab.home)
            StoreTab()
                .tabItem { Label("Store", systemImage: "square.grid.2x2") }
                .tag(Tab.store)
            BooksTab(library: state.library)
                .tabItem { Label("Books", systemImage: "books.vertical") }
                .tag(Tab.books)
            SettingsTab(ble: state.ble)
                .tabItem { Label("Settings", systemImage: "gearshape") }
                .tag(Tab.settings)
        }
        .tint(Theme.cobalt)
        .environmentObject(state)
        .task { await state.refreshStore() }
        .onChange(of: phase) { value in
            if value == .active { Task { await state.refreshInstalled() } }
        }
        .alert("Something went wrong", isPresented: alertShown) {
            Button("OK", role: .cancel) {}
        } message: {
            Text(state.alert ?? "")
        }
    }

    private var alertShown: Binding<Bool> {
        Binding(get: { state.alert != nil }, set: { if !$0 { state.alert = nil } })
    }
}

extension View {
    /// Destinations shared by every tab's navigation stack.
    func routes(_ state: AppState) -> some View {
        navigationDestination(for: Route.self) { route in
            switch route {
            case .app(let id): AppPage(id: id, ble: state.ble)
            case .book(let id): BookPage(id: id, library: state.library, ble: state.ble)
            case .dashboard: DashboardPage(ble: state.ble)
            }
        }
    }
}
