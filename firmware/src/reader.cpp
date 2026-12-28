#include "reader.h"

#include <Arduino.h>
#include <SDCardManager.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

#include <cache/PageCache.h>
#include <css/Css.h>
#include <FreeInkBook.h>
#include <layout/ChapterLayout.h>
#include <render/PageRenderer.h>
#include <text/Hyphenator.h>
#include <text/hyph_en_us.h>

#include <algorithm>
#include <new>

#include "book_fonts.h"
#include "text.h"

namespace companion {
namespace {

using namespace freeink::book;

// Page geometry on the 480x800 portrait frame. The header and the progress bar
// sit in the top and bottom margins.
constexpr int16_t kPageWidth = 480, kPageHeight = 800;
constexpr int16_t kMarginX = 28, kMarginTop = 62, kMarginBottom = 38;
constexpr uint16_t kFontPx = 26;

constexpr size_t kBookBytes = 768 * 1024;    // zip directory, contents, styles
constexpr size_t kWorkBytes = 384 * 1024;    // layout, page decode, pictures
constexpr size_t kIndexBytes = 64 * 1024;    // page index while a chapter is laid out
constexpr size_t kChapterBytes = 64 * 1024;  // page index of the open chapter
constexpr size_t kGlyphBytes = 96 * 1024;    // per face

void* bigAlloc(size_t n) {
#ifdef ESP_PLATFORM
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return malloc(n);
#endif
}

uint32_t fnv(uint32_t h, const void* data, size_t n) {
  const auto* p = static_cast<const uint8_t*>(data);
  while (n--) h = (h ^ *p++) * 16777619u;
  return h;
}

// The book file, held open only while one operation reads it, so that a transfer
// can replace it in between.
class SdBook : public BookSource {
 public:
  char path[144] = {};
  uint64_t bytes = 0;
  FsFile file;

  bool open() {
    file = SdMan.open(path, O_RDONLY);
    if (!file) return false;
    bytes = file.fileSize();
    return true;
  }
  void close() {
    if (file) file.close();
  }
  int32_t readAt(uint64_t offset, void* dst, uint32_t len) override {
    if (offset >= bytes) return 0;
    if (!file || !file.seekSet(static_cast<uint32_t>(offset))) return -1;
    return file.read(dst, len);
  }
  uint64_t size() const override { return bytes; }
};

class SdCache : public CacheStorage {
 public:
  char dir[152] = {};

  bool exists(const char* name) override { return SdMan.exists(path(name)); }
  bool remove(const char* name) override { return SdMan.remove(path(name)); }
  int64_t fileSize(const char* name) override {
    FsFile f = SdMan.open(path(name), O_RDONLY);
    if (!f) return -1;
    const int64_t n = f.fileSize();
    f.close();
    return n;
  }
  int32_t readAt(const char* name, uint32_t offset, void* dst, uint32_t len) override {
    FsFile f = SdMan.open(path(name), O_RDONLY);
    if (!f) return -1;
    const int32_t n = f.seekSet(offset) ? static_cast<int32_t>(f.read(dst, len)) : -1;
    f.close();
    return n;
  }
  // Written beside the target and renamed, so a cut-off write leaves no torn file.
  bool beginWrite(const char* name) override {
    snprintf(target, sizeof target, "%s", path(name));
    snprintf(temp, sizeof temp, "%s/writing", dir);
    out = SdMan.open(temp, O_WRONLY | O_CREAT | O_TRUNC);
    good = static_cast<bool>(out);
    return good;
  }
  bool write(const void* data, uint32_t len) override {
    good = good && out.write(data, len) == len;
    return good;
  }
  bool endWrite() override {
    if (out) out.close();
    if (good) {
      SdMan.remove(target);
      good = SdMan.rename(temp, target);
    }
    if (!good) SdMan.remove(temp);
    return good;
  }

 private:
  const char* path(const char* name) {
    snprintf(full, sizeof full, "%s/%s", dir, name);
    return full;
  }
  char full[192] = {}, target[192] = {}, temp[168] = {};
  FsFile out;
  bool good = false;
};

const char* message(BookStatus status) {
  switch (status) {
    case BookStatus::Encrypted: return "This book is copy protected (DRM), so it cannot be opened.";
    case BookStatus::OutOfMemory: return "This book is too large to open.";
    case BookStatus::IoError: return "Could not read the SD card.";
    default: return "This file is not a readable EPUB.";
  }
}

}  // namespace

struct EpubReader::State {
  uint8_t* memory = nullptr;
  Arena book, work, index, chapter;
  freeink::font::Arena glyphs[4];
  TtfFont faces[4];
  FontChain fonts;
  Hyphenator hyphenator;
  CssStylesheet css;
  LayoutParams params;
  SdBook source;
  SdCache cache;
  Book epub;
  PageCacheReader pages;
  uint32_t fingerprint = 0, hash = 0;
  int spine = -1;
  uint32_t page = 0;
  char posPath[160] = {};
  char title[96] = {};
  uint64_t totalBytes = 0, bytesBefore = 0, chapterBytes = 0;

  ~State() { free(memory); }
};

bool EpubReader::isOpen() const { return s_ != nullptr; }

const char* EpubReader::title() const { return s_ ? s_->title : ""; }

void EpubReader::close() {
  if (s_) {
    s_->~State();
    free(s_);
    s_ = nullptr;
  }
  error_ = nullptr;
}

void EpubReader::open(const char* file) {
  close();
  void* place = bigAlloc(sizeof(State));
  if (!place) {
    error_ = "Not enough memory to open this book.";
    return;
  }
  s_ = new (place) State();
  State& s = *s_;

  const size_t total = kBookBytes + kWorkBytes + kIndexBytes + kChapterBytes + 4 * kGlyphBytes;
  s.memory = static_cast<uint8_t*>(bigAlloc(total));
  if (!s.memory) {
    error_ = "Not enough memory to open this book.";
    return;
  }
  uint8_t* at = s.memory;
  auto take = [&at](Arena& arena, size_t n) {
    arena.init(at, n);
    at += n;
  };
  take(s.book, kBookBytes);
  take(s.work, kWorkBytes);
  take(s.index, kIndexBytes);
  take(s.chapter, kChapterBytes);

  static const struct {
    const uint8_t* data;
    uint32_t len;
    uint8_t style;
  } kFaces[4] = {{kBookRegular, sizeof kBookRegular, StyleNone},
                 {kBookBold, sizeof kBookBold, StyleBold},
                 {kBookItalic, sizeof kBookItalic, StyleItalic},
                 {kBookBoldItalic, sizeof kBookBoldItalic, StyleBold | StyleItalic}};
  for (int i = 0; i < 4; ++i) {
    s.glyphs[i].init(at, kGlyphBytes);
    at += kGlyphBytes;
    s.faces[i].setEmSizing(true);
    if (!s.faces[i].init(kFaces[i].data, kFaces[i].len, s.glyphs[i]) || !s.fonts.add(&s.faces[i], kFaces[i].style)) {
      error_ = "The reading font failed to load.";
      return;
    }
  }

  snprintf(s.source.path, sizeof s.source.path, "/books/%s", file);
  snprintf(s.posPath, sizeof s.posPath, "/books/.pos/%s.pos", file);
  snprintf(s.cache.dir, sizeof s.cache.dir, "/books/.cache/%s", file);
  if (!s.source.open()) {
    error_ = message(BookStatus::IoError);
    return;
  }

  const BookStatus status = s.epub.open(s.source, s.book, s.work);
  if (status != BookStatus::Ok || s.epub.spineCount() == 0) {
    s.source.close();
    error_ = message(status);
    return;
  }

  // The zip directory lists every entry's checksum, so its hash changes with the
  // book: pages laid out for an older file of the same name are thrown away.
  s.fingerprint = 2166136261u;
  uint32_t dirAt = 0, dirSize = 0;
  uint16_t entries = 0;
  if (ZipCatalog::locateCentralDirectory(s.source, &dirAt, &dirSize, &entries) == BookStatus::Ok) {
    uint8_t buf[256];
    for (uint32_t done = 0; done < dirSize;) {
      const int32_t n = s.source.readAt(dirAt + done, buf, std::min<uint32_t>(sizeof buf, dirSize - done));
      if (n <= 0) break;
      s.fingerprint = fnv(s.fingerprint, buf, n);
      done += n;
    }
  }
  for (const auto& face : kFaces) s.fingerprint = fnv(s.fingerprint, &face.len, sizeof face.len);

  CssStylesheetBuilder styles;
  if (styles.begin(s.book)) {
    for (size_t i = 0; i < s.epub.manifestCount(); ++i) {
      const ManifestItem* item = s.epub.manifestItem(i);
      if (strcmp(item->mediaType, "text/css")) continue;
      if (const ZipEntry* entry = s.epub.zip().find(item->href)) styles.addSheet(s.source, *entry, s.work);
    }
    s.css = styles.finish();
  }
  s.source.close();

  const char* language = s.epub.metadata().language;
  if (!*language) language = "en";
  s.params.pageWidth = kPageWidth;
  s.params.pageHeight = kPageHeight;
  s.params.marginLeft = s.params.marginRight = kMarginX;
  s.params.marginTop = kMarginTop;
  s.params.marginBottom = kMarginBottom;
  s.params.baseSizePx = kFontPx;
  s.params.language = language;
  s.params.font = &s.fonts;
  s.params.defaultAlign = TextAlign::Justify;
  s.params.stylesheet = &s.css;
  if (!strncasecmp(language, "en", 2) && s.hyphenator.init(k_hyph_en_us, k_hyph_en_us_size)) {
    s.params.hyphenator = &s.hyphenator;
  }
  s.hash = layoutGenerationHash(s.params, s.fingerprint);

  copyDisplay(s.title, *s.epub.metadata().title ? s.epub.metadata().title : file, sizeof s.title);

  for (size_t i = 0; i < s.epub.spineCount(); ++i) {
    const ZipEntry* entry = s.epub.zip().find(s.epub.spineItem(i)->href);
    if (entry) s.totalBytes += entry->uncompressedSize;
  }

  SdMan.ensureDirectoryExists("/books/.cache");
  char marker[176];
  snprintf(marker, sizeof marker, "%s/v%08lx", s.cache.dir, static_cast<unsigned long>(s.hash));
  if (!SdMan.exists(marker)) {
    if (SdMan.exists(s.cache.dir)) SdMan.removeDir(s.cache.dir);
    SdMan.ensureDirectoryExists(s.cache.dir);
    FsFile f = SdMan.open(marker, O_WRONLY | O_CREAT | O_TRUNC);
    if (f) f.close();
  }

  // The saved place: chapter, then characters into it.
  unsigned spine = 0;
  unsigned long offset = 0;
  FsFile pos = SdMan.open(s.posPath, O_RDONLY);
  if (pos) {
    char text[32] = {};
    if (pos.read(text, sizeof text - 1) > 0) sscanf(text, "%u %lu", &spine, &offset);
    pos.close();
  }
  if (spine >= s.epub.spineCount()) spine = offset = 0;

  // Start at the saved chapter, or the first after it that has anything on it.
  for (size_t i = spine; i < s.epub.spineCount(); ++i) {
    if (!loadChapter(static_cast<int>(i))) {
      if (error_) {
        s.spine = static_cast<int>(i);
        return;
      }
      continue;
    }
    s.page = i == spine ? s.pages.pageForChar(offset) : 0;
    savePosition();
    return;
  }
  error_ = "There is nothing to read in this book.";
}

// Makes `spine` the open chapter, laying it out first if needed. False if it has
// no pages; error_ is set if that was a failure rather than an empty chapter.
bool EpubReader::loadChapter(int spine) {
  State& s = *s_;
  const ManifestItem* item = s.epub.spineItem(spine);
  const ZipEntry* entry = s.epub.zip().find(item->href);
  if (!entry) return false;

  char name[32];
  pageCacheName(static_cast<uint16_t>(spine), s.hash, name, sizeof name);
  s.chapter.reset();
  s.spine = -1;
  BookStatus status = s.pages.open(s.cache, name, s.hash, s.chapter);
  if (status != BookStatus::Ok) {
    if (busy_) busy_();
    if (!s.source.open()) {
      error_ = message(BookStatus::IoError);
      return false;
    }
    s.index.reset();
    s.work.reset();
    PageCacheWriter writer;
    if (!writer.begin(s.cache, name, s.hash, s.index)) {
      s.source.close();
      error_ = "Could not write to the SD card.";
      return false;
    }
    uint32_t count = 0, chars = 0;
    status = ChapterLayout::layout(s.source, s.epub.zip(), *entry, item->href, s.params, s.work, writer, &count, &chars);
    s.source.close();
    writer.setTotalChars(chars);
    // A chapter that breaks part way still keeps the pages before the break.
    if (!writer.finish() || writer.failed()) {
      error_ = "Could not write to the SD card.";
      return false;
    }
    if (status != BookStatus::Ok && writer.pageCount() == 0) {
      s.cache.remove(name);
      error_ = status == BookStatus::OutOfMemory ? "This chapter is too large to show."
                                                 : "This chapter is damaged and cannot be shown.";
      return false;
    }
    s.chapter.reset();
    if (s.pages.open(s.cache, name, s.hash, s.chapter) != BookStatus::Ok) {
      error_ = "Could not read the SD card.";
      return false;
    }
  }
  if (s.pages.pageCount() == 0) return false;

  s.spine = spine;
  s.bytesBefore = 0;
  for (int i = 0; i < spine; ++i) {
    const ZipEntry* before = s.epub.zip().find(s.epub.spineItem(i)->href);
    if (before) s.bytesBefore += before->uncompressedSize;
  }
  s.chapterBytes = entry->uncompressedSize;
  return true;
}

bool EpubReader::turn(int delta) {
  if (!s_ || s_->spine < 0) return false;
  State& s = *s_;
  if (!error_) {
    if (delta > 0 && s.page + 1 < s.pages.pageCount()) {
      s.page++;
      savePosition();
      return true;
    }
    if (delta < 0 && s.page > 0) {
      s.page--;
      savePosition();
      return true;
    }
  }
  const int from = s.spine;
  const uint32_t page = s.page;
  for (int i = from + delta; i >= 0 && i < static_cast<int>(s.epub.spineCount()); i += delta) {
    error_ = nullptr;
    if (loadChapter(i)) {
      s.page = delta > 0 ? 0 : s.pages.pageCount() - 1;
      savePosition();
      return true;
    }
    if (error_) {  // stop on the broken chapter; the next turn goes past it
      s.spine = i;
      return true;
    }
  }
  // Nothing further that way: put the chapter we came from back.
  error_ = nullptr;
  if (loadChapter(from)) s.page = page;
  else s.spine = from;
  return false;
}

void EpubReader::savePosition() {
  State& s = *s_;
  if (s.spine < 0) return;
  FsFile f = SdMan.open(s.posPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return;
  char text[32];
  const int n = snprintf(text, sizeof text, "%d %lu", s.spine, static_cast<unsigned long>(s.pages.charStart(s.page)));
  f.write(text, n);
  f.close();
}

int EpubReader::percent() const {
  if (!s_ || s_->spine < 0 || error_ || !s_->totalBytes) return 0;
  const State& s = *s_;
  const uint64_t done = s.bytesBefore + s.chapterBytes * (s.page + 1) / s.pages.pageCount();
  return static_cast<int>(done * 100 / s.totalBytes);
}

void EpubReader::draw(uint8_t* framebuffer, int width, int height, int widthBytes) {
  if (!s_ || s_->spine < 0 || error_) return;
  State& s = *s_;
  s.work.reset();
  Page page{};
  if (s.pages.readPage(s.page, s.work, &page) != BookStatus::Ok) {
    char name[32];  // laid out again next time
    pageCacheName(static_cast<uint16_t>(s.spine), s.hash, name, sizeof name);
    s.cache.remove(name);
    error_ = "Could not read this page.";
    return;
  }
  FrameTarget target{framebuffer,
                     static_cast<int16_t>(width),
                     static_cast<int16_t>(height),
                     static_cast<int16_t>(widthBytes),
                     FrameFormat::Mono1Dithered,
                     FrameRotation::Portrait};
  PageRenderer::renderText(page, s.fonts, target);
  if (page.imageCount && s.source.open()) {
    PageRenderer::renderImages(page, s.source, s.epub.zip(), s.work, target);
    s.source.close();
  }
}

}  // namespace companion
