import Foundation
#if canImport(FoundationXML)
import FoundationXML
#endif

struct Chapter: Codable, Equatable {
    var title: String
    var paragraphs: [String]
}

enum BookError: LocalizedError {
    case invalid(String)

    var errorDescription: String? {
        switch self {
        case .invalid(let reason): return reason
        }
    }
}

/// A book read from an .epub, .txt or .md file.
struct BookFile {
    var title: String
    var author: String?
    var chapters: [Chapter]
    var cover: Data?
    /// The book as plain UTF-8 text. The X4 gets this for text files.
    var deviceText: Data
    /// An EPUB as it was added. The X4 gets this and lays it out itself.
    var original: Data?

    /// The X4 refuses larger books.
    static let maxDeviceBytes = 4 * 1024 * 1024
    static let maxDeviceEpubBytes = 16 * 1024 * 1024

    static func read(_ data: Data, fileName: String) throws -> BookFile {
        let base = (fileName as NSString).deletingPathExtension
        let book: BookFile
        switch (fileName as NSString).pathExtension.lowercased() {
        case "epub": book = try epub(data, fallbackTitle: base)
        case "txt", "text", "md", "markdown": book = try plain(data, title: base)
        default: throw BookError.invalid("Only EPUB, TXT and MD books can be added.")
        }
        guard (book.original?.count ?? 0) <= maxDeviceEpubBytes else {
            throw BookError.invalid("This EPUB is larger than 16 MB, which is the X4's limit.")
        }
        guard book.deviceText.count <= maxDeviceBytes else {
            throw BookError.invalid("This book has more than 4 MB of text, which is the X4's limit.")
        }
        return book
    }

    // MARK: - Plain text

    private static func plain(_ data: Data, title: String) throws -> BookFile {
        let text = decode(data)
            .replacingOccurrences(of: "\r\n", with: "\n")
            .replacingOccurrences(of: "\r", with: "\n")
        let paragraphs = text.components(separatedBy: "\n\n")
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        guard !paragraphs.isEmpty else { throw BookError.invalid("This file has no text in it.") }
        return BookFile(title: title.replacingOccurrences(of: "_", with: " "), author: nil,
                        chapters: [Chapter(title: "", paragraphs: paragraphs)], cover: nil,
                        deviceText: Data(text.utf8))
    }

    private static func decode(_ data: Data) -> String {
        if data.starts(with: [0xFF, 0xFE]) || data.starts(with: [0xFE, 0xFF]),
           let text = String(data: data, encoding: .utf16) { return text }
        let body = data.starts(with: [0xEF, 0xBB, 0xBF]) ? Data(data.dropFirst(3)) : data
        return String(data: body, encoding: .utf8)
            ?? String(data: body, encoding: .windowsCP1252)
            ?? String(data: body, encoding: .isoLatin1)
            ?? String(decoding: body, as: UTF8.self)
    }

    // MARK: - EPUB

    private static func epub(_ data: Data, fallbackTitle: String) throws -> BookFile {
        guard let zip = ZipArchive(data), let container = zip.file("META-INF/container.xml"),
              let packagePath = PackageReader(container).rootFile, let packageData = zip.file(packagePath) else {
            throw BookError.invalid("This is not a readable EPUB file.")
        }
        let package = PackageReader(packageData)
        let folder = (packagePath as NSString).deletingLastPathComponent
        let paths = package.spine.compactMap { package.items[$0] }
            .filter { $0.type.contains("html") || $0.type.isEmpty }
            .map { resolve($0.href, in: folder) }

        // Fonts may be listed here too; only encrypted chapters mean copy protection.
        if let list = zip.file("META-INF/encryption.xml") {
            let encrypted = Set(PackageReader(list).encrypted.map { $0.removingPercentEncoding ?? $0 })
            if paths.contains(where: { encrypted.contains($0) }) {
                throw BookError.invalid("This EPUB is copy-protected (DRM), so it can't be opened here.")
            }
        }

        let documents = paths.compactMap { zip.file($0) }.map { HTMLText.blocks(decode($0)) }
        let chapters = split(documents)
        guard !chapters.isEmpty else { throw BookError.invalid("No text was found in this EPUB.") }

        let title = package.title?.isEmpty == false ? package.title! : fallbackTitle
        let coverItem = package.items.values.first { $0.properties.contains("cover-image") }
            ?? package.coverID.flatMap { package.items[$0] }
        let cover = coverItem.flatMap { $0.type.hasPrefix("image/") ? zip.file(resolve($0.href, in: folder)) : nil }

        var text = title + "\n"
        if let author = package.author { text += author + "\n" }
        for chapter in chapters {
            text += "\n"
            if !chapter.title.isEmpty { text += chapter.title + "\n\n" }
            text += chapter.paragraphs.joined(separator: "\n\n") + "\n"
        }
        return BookFile(title: title, author: package.author, chapters: chapters, cover: cover,
                        deviceText: Data(text.utf8), original: data)
    }

    /// Splits at the book's top two heading levels. A book without headings gets one part per file.
    static func split(_ documents: [[TextBlock]]) -> [Chapter] {
        let levels = Set(documents.joined().map { $0.level }.filter { $0 > 0 }).sorted()
        guard !levels.isEmpty else {
            let filled = documents.filter { !$0.isEmpty }
            return filled.enumerated().map { index, blocks in
                Chapter(title: filled.count > 1 ? "Part \(index + 1)" : "", paragraphs: blocks.map { $0.text })
            }
        }
        let deepest = levels.prefix(2).last!
        var out: [Chapter] = []
        for blocks in documents {
            for block in blocks {
                if block.level == 0 || block.level > deepest {
                    if out.isEmpty { out.append(Chapter(title: "", paragraphs: [])) }
                    out[out.count - 1].paragraphs.append(block.text)
                } else {
                    let heading = block.text.replacingOccurrences(of: "\n", with: " ")
                    // "Chapter 1" directly followed by its name is one title.
                    if let last = out.last, last.paragraphs.isEmpty, !last.title.isEmpty,
                       last.title.count + heading.count < 90 {
                        out[out.count - 1].title += ": " + heading
                    } else {
                        out.append(Chapter(title: heading, paragraphs: []))
                    }
                }
            }
        }
        return out
    }

    /// Resolves a link inside the book to a path in the archive.
    static func resolve(_ href: String, in folder: String) -> String {
        let path = href.split(separator: "#", maxSplits: 1, omittingEmptySubsequences: false).first.map(String.init) ?? href
        var parts = path.hasPrefix("/") ? [] : folder.split(separator: "/").map(String.init)
        for part in (path.removingPercentEncoding ?? path).split(separator: "/") {
            if part == ".." {
                _ = parts.popLast()
            } else if part != "." {
                parts.append(String(part))
            }
        }
        return parts.joined(separator: "/")
    }
}

/// Collects what we need from container.xml, the package file and encryption.xml.
private final class PackageReader: NSObject, XMLParserDelegate {
    struct Item {
        let href: String
        let type: String
        let properties: String
    }

    var rootFile: String?
    var title: String?
    var author: String?
    var coverID: String?
    var items: [String: Item] = [:]
    var spine: [String] = []
    var encrypted: [String] = []

    private var text = ""

    init(_ data: Data) {
        super.init()
        let parser = XMLParser(data: data)
        parser.delegate = self
        _ = parser.parse()
    }

    private func local(_ name: String) -> String {
        name.split(separator: ":").last.map { $0.lowercased() } ?? name
    }

    func parser(_ parser: XMLParser, didStartElement elementName: String, namespaceURI: String?,
                qualifiedName qName: String?, attributes: [String: String] = [:]) {
        text = ""
        switch local(elementName) {
        case "rootfile":
            if rootFile == nil { rootFile = attributes["full-path"] }
        case "item":
            if let id = attributes["id"], let href = attributes["href"] {
                items[id] = Item(href: href, type: attributes["media-type"] ?? "",
                                 properties: attributes["properties"] ?? "")
            }
        case "itemref":
            if let id = attributes["idref"] { spine.append(id) }
        case "meta":
            if attributes["name"] == "cover" { coverID = attributes["content"] }
        case "cipherreference":
            if let uri = attributes["URI"] { encrypted.append(uri) }
        default:
            break
        }
    }

    func parser(_ parser: XMLParser, foundCharacters string: String) {
        text += string
    }

    func parser(_ parser: XMLParser, didEndElement elementName: String, namespaceURI: String?,
                qualifiedName qName: String?) {
        let value = text.split(whereSeparator: { $0.isWhitespace }).joined(separator: " ")
        switch local(elementName) {
        case "title":
            if title == nil && !value.isEmpty { title = value }
        case "creator":
            if author == nil && !value.isEmpty { author = value }
        default:
            break
        }
        text = ""
    }
}
