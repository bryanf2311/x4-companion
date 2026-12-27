import SwiftUI
import UniformTypeIdentifiers

struct BooksTab: View {
    @EnvironmentObject private var state: AppState
    @ObservedObject var library: BookLibrary
    @State private var choosing = false
    @State private var adding = false

    private static let types: [UTType] = [.epub, .plainText, UTType(filenameExtension: "md")].compactMap { $0 }
    private let columns = [GridItem(.adaptive(minimum: 140), spacing: 20, alignment: .top)]

    var body: some View {
        NavigationStack {
            ScrollView {
                if library.books.isEmpty {
                    empty
                } else {
                    LazyVGrid(columns: columns, alignment: .leading, spacing: 26) {
                        ForEach(library.books) { book in
                            NavigationLink(value: Route.book(book.id)) { cell(book) }.buttonStyle(.plain)
                        }
                    }
                    .padding(.horizontal, 20)
                    .padding(.vertical, 12)
                }
            }
            .page()
            .navigationTitle("Books")
            .toolbar {
                if adding {
                    ProgressView()
                } else {
                    Button { choosing = true } label: { Label("Add books", systemImage: "plus") }
                }
            }
            .routes(state)
        }
        .fileImporter(isPresented: $choosing, allowedContentTypes: Self.types,
                      allowsMultipleSelection: true) { result in
            guard case .success(let urls) = result else { return }
            adding = true
            Task {
                await state.addBooks(urls)
                adding = false
            }
        }
    }

    private var empty: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Add your first book").font(.headline).foregroundStyle(Theme.ink)
            Text("Choose EPUB, TXT or MD files. Read them here, or send them to the X4 and read with the phone off.")
                .font(.subheadline).foregroundStyle(Theme.muted)
            Button("Choose files") { choosing = true }.buttonStyle(InkButtonStyle()).disabled(adding)
        }
        .card()
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
    }

    private func cell(_ book: Book) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            BookCover(book: book, url: library.coverURL(book.id))
            Text(book.title).font(.subheadline.weight(.semibold)).foregroundStyle(Theme.ink)
                .lineLimit(2).multilineTextAlignment(.leading)
            if state.sendingBook == book.id {
                ProgressView(value: state.sendProgress).tint(Theme.cobalt)
            } else if book.sentAt != nil {
                Label("Sent to X4", systemImage: "checkmark").font(.caption).foregroundStyle(Theme.muted)
            } else if let author = book.author {
                Text(author).font(.caption).foregroundStyle(Theme.muted).lineLimit(1)
            }
        }
    }
}

/// A cover as e-ink shows it: in greys. Books without one get a typeset cover.
struct BookCover: View {
    let book: Book
    let url: URL
    @State private var image: UIImage?

    var body: some View {
        Color.clear
            .aspectRatio(2.0 / 3.0, contentMode: .fit)
            .overlay {
                if let image {
                    Image(uiImage: image).resizable().scaledToFill().grayscale(1).contrast(1.08)
                } else {
                    typeset
                }
            }
            .background(Theme.panel)
            .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous)
                .strokeBorder(Color.black.opacity(0.15), lineWidth: 0.5))
            .accessibilityHidden(true)
            .task(id: url) {
                let url = url
                image = await Task.detached(priority: .utility) { () -> UIImage? in
                    guard let data = try? Data(contentsOf: url), let full = UIImage(data: data),
                          full.size.width > 0 else { return nil }
                    let scale = min(1, 480 / full.size.width)
                    return full.preparingThumbnail(of: CGSize(width: full.size.width * scale,
                                                              height: full.size.height * scale))
                }.value
            }
    }

    private var typeset: some View {
        VStack(alignment: .leading) {
            Text(book.title)
                .font(.system(size: 19, weight: .bold, design: .serif))
                .minimumScaleFactor(0.6)
                .multilineTextAlignment(.leading)
            Spacer(minLength: 6)
            if let author = book.author {
                Text(author).font(.system(size: 11, design: .serif)).lineLimit(2)
            }
        }
        .foregroundStyle(Theme.panelInk)
        .padding(14)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }
}

/// One book: read it here, or send it to the X4.
struct BookPage: View {
    let id: UUID
    @ObservedObject var library: BookLibrary
    @ObservedObject var ble: BLEClient
    @EnvironmentObject private var state: AppState
    @Environment(\.dismiss) private var dismiss
    @State private var reading = false
    @State private var confirmDelete = false

    var body: some View {
        ScrollView {
            if let book = library.book(id) {
                VStack(spacing: 24) {
                    BookCover(book: book, url: library.coverURL(id)).frame(width: 170)
                    VStack(spacing: 6) {
                        Text(book.title).font(.title2.weight(.bold)).foregroundStyle(Theme.ink)
                        if let author = book.author { Text(author).foregroundStyle(Theme.muted) }
                        Text(facts(book)).font(.footnote).foregroundStyle(Theme.muted).padding(.top, 2)
                    }
                    .multilineTextAlignment(.center)
                    actions(book)
                }
                .padding(.horizontal, 20)
                .padding(.vertical, 16)
            }
        }
        .page()
        .navigationTitle("")
        .navigationBarTitleDisplayMode(.inline)
        .fullScreenCover(isPresented: $reading) { ReaderView(id: id, library: library) }
        .confirmationDialog("Remove this book?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Remove from iPhone", role: .destructive) {
                dismiss()
                library.delete(id)
            }
        } message: {
            Text("A copy you sent to the X4 stays there.")
        }
    }

    @ViewBuilder private func actions(_ book: Book) -> some View {
        VStack(spacing: 12) {
            Button(book.openedAt == nil ? "Read" : "Continue reading") { reading = true }
                .buttonStyle(InkButtonStyle())
            if state.sendingBook == id {
                TransferBar(label: "Sending to the X4", value: state.sendProgress).card()
            } else {
                Button(book.sentAt == nil ? "Send to the X4" : "Send to the X4 again") {
                    Task { await state.sendBook(book) }
                }
                .buttonStyle(OutlineButtonStyle())
                .disabled(!ble.isReady || state.sendingBook != nil)
                if !ble.isReady {
                    Text("The X4 is not connected. Connect it on the Home tab.")
                        .font(.footnote).foregroundStyle(Theme.muted)
                }
            }
            Button("Remove from iPhone") { confirmDelete = true }
                .font(.body.weight(.medium)).foregroundStyle(Theme.bad)
                .frame(minHeight: 44)
                .disabled(state.sendingBook == id)
        }
    }

    private func facts(_ book: Book) -> String {
        var parts: [String] = []
        if book.chapterCount > 1 { parts.append("\(book.chapterCount) sections") }
        parts.append(ByteCountFormatter.string(fromByteCount: Int64(book.textBytes), countStyle: .file) + " of text")
        if let sent = book.sentAt {
            parts.append("sent " + sent.formatted(date: .abbreviated, time: .omitted))
        }
        return parts.joined(separator: " · ")
    }
}
