import SwiftUI

/// Reads a book on the iPhone, one section at a time.
struct ReaderView: View {
    let id: UUID
    let library: BookLibrary
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var phase
    @AppStorage("reader.size") private var size = 19.0
    @State private var chapters: [Chapter] = []
    @State private var index = 0
    @State private var position = Position()

    /// Which paragraphs are on screen. A class, so that scrolling does not redraw the page.
    private final class Position {
        struct Place: Hashable {
            let chapter: Int
            let paragraph: Int
        }
        var visible: Set<Place> = []
        var restore = 0
    }

    var body: some View {
        NavigationStack {
            Group {
                if chapters.isEmpty {
                    ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                    section(chapters[index], number: index)
                }
            }
            .background(Theme.card.ignoresSafeArea())
            .navigationTitle(chapters.isEmpty ? "" : name(index))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Done") {
                        save()
                        dismiss()
                    }
                }
                ToolbarItemGroup(placement: .primaryAction) {
                    Menu {
                        Button("Larger text") { size = min(size + 2, 33) }.disabled(size >= 33)
                        Button("Smaller text") { size = max(size - 2, 13) }.disabled(size <= 13)
                    } label: {
                        Label("Text size", systemImage: "textformat.size")
                    }
                    if chapters.count > 1 {
                        Menu {
                            ForEach(chapters.indices, id: \.self) { i in
                                Button { go(to: i) } label: {
                                    if i == index { Label(name(i), systemImage: "checkmark") } else { Text(name(i)) }
                                }
                            }
                        } label: {
                            Label("Contents", systemImage: "list.bullet")
                        }
                    }
                }
            }
        }
        .tint(Theme.cobalt)
        .task {
            let loaded = await library.chapters(id)
            guard !loaded.isEmpty else {
                dismiss()
                return
            }
            let book = library.book(id)
            index = min(max(book?.chapter ?? 0, 0), loaded.count - 1)
            position.restore = book?.paragraph ?? 0
            chapters = loaded
            library.update(id) { $0.openedAt = Date() }
        }
        .onChange(of: phase) { value in
            if value != .active { save() }
        }
    }

    private func section(_ chapter: Chapter, number: Int) -> some View {
        ScrollViewReader { proxy in
            ScrollView {
                LazyVStack(alignment: .leading, spacing: size * 0.85) {
                    if !chapter.title.isEmpty {
                        Text(chapter.title)
                            .font(.system(size: size * 1.45, weight: .bold, design: .serif))
                            .padding(.bottom, size * 0.4)
                            .accessibilityAddTraits(.isHeader)
                    }
                    ForEach(chapter.paragraphs.indices, id: \.self) { i in
                        Text(chapter.paragraphs[i])
                            .font(.system(size: size, design: .serif))
                            .lineSpacing(size * 0.36)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .id(i)
                            .onAppear { position.visible.insert(.init(chapter: number, paragraph: i)) }
                            .onDisappear { position.visible.remove(.init(chapter: number, paragraph: i)) }
                    }
                    steps
                }
                .foregroundStyle(Theme.ink)
                .padding(.horizontal, 24)
                .padding(.vertical, 20)
            }
            .onAppear {
                let target = position.restore
                position.restore = 0
                guard target > 0, target < chapter.paragraphs.count else { return }
                DispatchQueue.main.async { proxy.scrollTo(target, anchor: .top) }
            }
        }
        .id(number)  // a new section starts at its top
    }

    private var steps: some View {
        HStack(spacing: 12) {
            if index > 0 {
                Button("Previous") { go(to: index - 1) }.buttonStyle(OutlineButtonStyle())
            }
            if index + 1 < chapters.count {
                Button("Next") { go(to: index + 1) }.buttonStyle(InkButtonStyle())
            }
        }
        .padding(.top, 20)
    }

    private func name(_ i: Int) -> String {
        chapters[i].title.isEmpty ? (library.book(id)?.title ?? "Start") : chapters[i].title
    }

    private func go(to i: Int) {
        guard chapters.indices.contains(i), i != index else { return }
        position.restore = 0
        index = i
        library.update(id) {
            $0.chapter = i
            $0.paragraph = 0
        }
    }

    private func save() {
        guard !chapters.isEmpty, let first = position.visible.filter({ $0.chapter == index }).map({ $0.paragraph }).min() else { return }
        library.update(id) {
            $0.chapter = index
            $0.paragraph = first
        }
    }
}
