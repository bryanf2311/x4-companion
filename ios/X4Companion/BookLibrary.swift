import Foundation

struct Book: Codable, Identifiable, Equatable {
    let id: UUID
    var title: String
    var author: String?
    var addedAt: Date
    var chapterCount: Int
    var textBytes: Int
    /// Its file name on the X4.
    var deviceName: String
    var sentAt: Date?
    // Reading position on this iPhone.
    var chapter = 0
    var paragraph = 0
    var openedAt: Date?
}

/// The books added on this iPhone. Each has a folder with its text, chapters and cover.
@MainActor
final class BookLibrary: ObservableObject {
    @Published private(set) var books: [Book] = []

    private let folder: URL

    init() {
        let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        folder = support.appendingPathComponent("library", isDirectory: true)
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        if let data = try? Data(contentsOf: folder.appendingPathComponent("index.json")),
           let list = try? JSONDecoder().decode([Book].self, from: data) {
            books = list
        }
    }

    func add(_ url: URL) async throws {
        let id = UUID()
        let target = directory(id)
        let file = try await Task.detached(priority: .userInitiated) { () throws -> BookFile in
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            let file = try BookFile.read(try Data(contentsOf: url), fileName: url.lastPathComponent)
            do {
                try FileManager.default.createDirectory(at: target, withIntermediateDirectories: true)
                try file.deviceText.write(to: target.appendingPathComponent("device.txt"))
                try JSONEncoder().encode(file.chapters).write(to: target.appendingPathComponent("chapters.json"))
                if let original = file.original { try original.write(to: target.appendingPathComponent("book.epub")) }
                if let cover = file.cover { try cover.write(to: target.appendingPathComponent("cover")) }
            } catch {
                try? FileManager.default.removeItem(at: target)
                throw error
            }
            return file
        }.value
        books.insert(Book(id: id, title: file.title, author: file.author, addedAt: Date(),
                          chapterCount: file.chapters.count, textBytes: file.deviceText.count,
                          deviceName: Self.deviceName(file.title, type: file.original == nil ? "txt" : "epub",
                                                      taken: Set(books.map { $0.deviceName }))),
                     at: 0)
        save()
    }

    func book(_ id: UUID) -> Book? { books.first { $0.id == id } }

    func update(_ id: UUID, _ change: (inout Book) -> Void) {
        guard let index = books.firstIndex(where: { $0.id == id }) else { return }
        change(&books[index])
        save()
    }

    func delete(_ id: UUID) {
        books.removeAll { $0.id == id }
        save()
        try? FileManager.default.removeItem(at: directory(id))
    }

    /// What goes to the X4 under `book.deviceName`.
    func deviceFile(_ book: Book) throws -> Data {
        let name = book.deviceName.hasSuffix(".epub") ? "book.epub" : "device.txt"
        return try Data(contentsOf: directory(book.id).appendingPathComponent(name))
    }

    func coverURL(_ id: UUID) -> URL { directory(id).appendingPathComponent("cover") }

    func chapters(_ id: UUID) async -> [Chapter] {
        let file = directory(id).appendingPathComponent("chapters.json")
        return await Task.detached(priority: .userInitiated) {
            (try? JSONDecoder().decode([Chapter].self, from: Data(contentsOf: file))) ?? []
        }.value
    }

    private func directory(_ id: UUID) -> URL {
        folder.appendingPathComponent(id.uuidString, isDirectory: true)
    }

    private func save() {
        guard let data = try? JSONEncoder().encode(books) else { return }
        try? data.write(to: folder.appendingPathComponent("index.json"), options: .atomic)
    }

    /// The X4 allows ASCII letters, digits, ".", "-" and "_", at most 40 characters. It shows "_" as a space.
    nonisolated static func deviceName(_ title: String, type: String = "txt", taken: Set<String>) -> String {
        let plain = title.folding(options: [.diacriticInsensitive, .widthInsensitive], locale: nil)
        let words = plain.replacingOccurrences(of: "’", with: "").replacingOccurrences(of: "'", with: "")
            .split { !($0.isASCII && ($0.isLetter || $0.isNumber || $0 == "-")) }
        let joined = words.joined(separator: "_")
        let stem = joined.isEmpty ? "Book"
            : String(joined.prefix(32)).trimmingCharacters(in: CharacterSet(charactersIn: "_-"))
        var name = "\(stem).\(type)"
        var number = 2
        while taken.contains(where: { $0.caseInsensitiveCompare(name) == .orderedSame }) {
            name = "\(stem)_\(number).\(type)"
            number += 1
        }
        return name
    }
}
