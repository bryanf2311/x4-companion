#include "reader.h"

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_system.h>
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
#include <time.h>

#include <ArduinoJson.h>

#include "book_fonts.h"
#include "text.h"

namespace companion {
namespace {

using namespace freeink::book;

// Page geometry on the 480x800 portrait frame. The header and the progress bar
// sit in the top and bottom margins.
constexpr int16_t kPageWidth = 480, kPageHeight = 800;
constexpr int16_t kMarginTop = 62, kMarginBottom = 38;
constexpr int16_t kMargins[] = {16, 28, 46};
constexpr uint16_t kFontPx[] = {22, 24, 26, 30, 34};
constexpr uint16_t kSpacing[] = {90, 100, 122};
constexpr size_t kMaxHighlight = 1500;  // bytes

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

// Spaces and hyphens change with the layout; the letters do not.
std::string letters(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c != ' ' && c != '-') out += c;
  }
  return out;
}

bool endsSentence(const std::string& w) {
  size_t n = w.size();
  while (n) {
    const unsigned char c = w[n - 1];
    if (c == '"' || c == '\'' || c == ')' || c == ']') n--;
    else if (n >= 3 && static_cast<unsigned char>(w[n - 3]) == 0xE2 && static_cast<unsigned char>(w[n - 2]) == 0x80 &&
             (c == 0x9D || c == 0x99))
      n -= 3;  // closing curly quotes
    else break;
  }
  return n && (w[n - 1] == '.' || w[n - 1] == '!' || w[n - 1] == '?');
}

uint32_t decode(const char* text, uint32_t len, uint32_t& i) {
  const uint8_t b = static_cast<uint8_t>(text[i++]);
  int extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
  uint32_t cp = extra == 3 ? b & 7 : extra == 2 ? b & 15 : extra == 1 ? b & 31 : b;
  while (extra-- > 0 && i < len && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80) cp = cp << 6 | (text[i++] & 0x3F);
  return cp;
}

// A rectangle in logical portrait coordinates, painted black or inverted.
void paint(uint8_t* fb, int width, int height, int widthBytes, int x, int y, int w, int h, bool invert) {
  for (int ly = std::max(y, 0); ly < std::min(y + h, width); ++ly) {
    for (int lx = std::max(x, 0); lx < std::min(x + w, height); ++lx) {
      const int px = ly, py = height - 1 - lx;
      uint8_t& byte = fb[py * widthBytes + (px >> 3)];
      const uint8_t bit = 0x80 >> (px & 7);
      if (invert) byte ^= bit;
      else byte &= ~bit;
    }
  }
}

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
  char file[128] = {};
  bool isText = false;  // .txt or .md: one chapter, no container
  char author[96] = {};
  char posPath[160] = {};
  char title[96] = {};
  uint64_t totalBytes = 0, bytesBefore = 0, chapterBytes = 0;

  ~State() { free(memory); }
};

bool EpubReader::isOpen() const { return s_ != nullptr; }

const char* EpubReader::title() const { return s_ ? s_->title : ""; }

namespace {
bool isPlainName(const char* n) {
  const char* dot = strrchr(n, '.');
  return dot && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".md"));
}
}  // namespace

void EpubReader::close() {
  if (s_) {
    s_->~State();
    free(s_);
    s_ = nullptr;
  }
  error_ = nullptr;
  words_.clear();
  words_.shrink_to_fit();
  clearSelection();
  bookmarked_ = false;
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

  s.isText = isPlainName(file);
  snprintf(s.file, sizeof s.file, "%s", file);
  const BookStatus status = s.isText ? BookStatus::Ok : s.epub.open(s.source, s.book, s.work);
  if (status != BookStatus::Ok || (!s.isText && s.epub.spineCount() == 0)) {
    s.source.close();
    error_ = message(status);
    return;
  }

  // The zip directory lists every entry's checksum, so its hash changes with the
  // book: pages laid out for an older file of the same name are thrown away.
  s.fingerprint = 2166136261u;
  uint32_t dirAt = 0, dirSize = 0;
  uint16_t entries = 0;
  if (s.isText) {
    dirSize = static_cast<uint32_t>(s.source.size());  // the file itself
  }
  if (s.isText || ZipCatalog::locateCentralDirectory(s.source, &dirAt, &dirSize, &entries) == BookStatus::Ok) {
    uint8_t buf[256];
    for (uint32_t done = 0; done < dirSize;) {
      const int32_t n = s.source.readAt(dirAt + done, buf, std::min<uint32_t>(sizeof buf, dirSize - done));
      if (n <= 0) break;
      s.fingerprint = fnv(s.fingerprint, buf, n);
      done += n;
    }
  }
  for (const auto& face : kFaces) s.fingerprint = fnv(s.fingerprint, &face.len, sizeof face.len);

  // A text file's title is its first line; a saved article has its site below it.
  char head[240] = {};
  if (s.isText) {
    const int32_t n = s.source.readAt(0, head, sizeof head - 1);
    if (n > 0) head[n] = '\0';
  }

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

  const char* language = s.isText ? "en" : s.epub.metadata().language;
  if (!*language) language = "en";
  s.params.pageWidth = kPageWidth;
  s.params.pageHeight = kPageHeight;
  s.params.marginLeft = s.params.marginRight = kMargins[style_.margins % 3];
  s.params.marginTop = kMarginTop;
  s.params.marginBottom = kMarginBottom;
  s.params.baseSizePx = kFontPx[style_.size % 5];
  s.params.lineSpacingPct = kSpacing[style_.spacing % 3];
  s.params.language = language;
  s.params.font = &s.fonts;
  s.params.defaultAlign = style_.justify ? TextAlign::Justify : TextAlign::Left;
  s.params.stylesheet = &s.css;
  if (!strncasecmp(language, "en", 2) && s.hyphenator.init(k_hyph_en_us, k_hyph_en_us_size)) {
    s.params.hyphenator = &s.hyphenator;
  }
  s.hash = layoutGenerationHash(s.params, s.fingerprint);

  if (s.isText) {
    char* second = strchr(head, '\n');
    if (second) *second++ = '\0';
    char* third = second ? strchr(second, '\n') : nullptr;
    if (third) *third++ = '\0';
    const size_t n = strlen(head);
    copyDisplay(s.title, n && n < 200 ? head : file, sizeof s.title);
    if (third && (*third == '\n' || *third == '\r') && strlen(second) < 80) {
      copyDisplay(s.author, second, sizeof s.author);
    }
    s.totalBytes = s.source.size();
  } else {
    copyDisplay(s.title, *s.epub.metadata().title ? s.epub.metadata().title : file, sizeof s.title);
    snprintf(s.author, sizeof s.author, "%s", s.epub.metadata().author);
    for (size_t i = 0; i < s.epub.spineCount(); ++i) {
      const ZipEntry* entry = s.epub.zip().find(s.epub.spineItem(i)->href);
      if (entry) s.totalBytes += entry->uncompressedSize;
    }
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
  const size_t chapters = s.isText ? 1 : s.epub.spineCount();
  FsFile pos = SdMan.open(s.posPath, O_RDONLY);
  if (pos) {
    char text[32] = {};
    // One number is a place saved by the old text pager: bytes into the file.
    if (pos.read(text, sizeof text - 1) > 0 && sscanf(text, "%u %lu", &spine, &offset) == 1 && s.isText) {
      offset = spine;
      spine = 0;
    }
    pos.close();
  }
  if (spine >= chapters) spine = offset = 0;

  // Start at the saved chapter, or the first after it that has anything on it.
  for (size_t i = spine; i < chapters; ++i) {
    if (!loadChapter(static_cast<int>(i))) {
      if (error_) {
        s.spine = static_cast<int>(i);
        return;
      }
      continue;
    }
    s.page = i == spine ? s.pages.pageForChar(offset) : 0;
    savePosition();
    refreshPageState();
    return;
  }
  error_ = "There is nothing to read in this book.";
}

// Makes `spine` the open chapter, laying it out first if needed. False if it has
// no pages; error_ is set if that was a failure rather than an empty chapter.
bool EpubReader::loadChapter(int spine) {
  State& s = *s_;
  const ManifestItem* item = s.isText ? nullptr : s.epub.spineItem(spine);
  const ZipEntry* entry = s.isText ? nullptr : s.epub.zip().find(item->href);
  if (!s.isText && !entry) return false;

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
    status = s.isText ? ChapterLayout::layoutPlainText(s.source, s.params, s.work, writer, &count, &chars)
                      : ChapterLayout::layout(s.source, s.epub.zip(), *entry, item->href, s.params, s.work, writer, &count,
                                              &chars);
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
  for (int i = 0; !s.isText && i < spine; ++i) {
    const ZipEntry* before = s.epub.zip().find(s.epub.spineItem(i)->href);
    if (before) s.bytesBefore += before->uncompressedSize;
  }
  s.chapterBytes = s.isText ? s.totalBytes : entry->uncompressedSize;
  return true;
}

bool EpubReader::turn(int delta) {
  if (!s_ || s_->spine < 0) return false;
  State& s = *s_;
  clearSelection();
  const int chapters = s.isText ? 1 : static_cast<int>(s.epub.spineCount());
  if (!error_) {
    if (delta > 0 && s.page + 1 < s.pages.pageCount()) {
      s.page++;
      savePosition();
      refreshPageState();
      return true;
    }
    if (delta < 0 && s.page > 0) {
      s.page--;
      savePosition();
      refreshPageState();
      return true;
    }
  }
  const int from = s.spine;
  const uint32_t page = s.page;
  for (int i = from + delta; i >= 0 && i < chapters; i += delta) {
    error_ = nullptr;
    if (loadChapter(i)) {
      s.page = delta > 0 ? 0 : s.pages.pageCount() - 1;
      savePosition();
      refreshPageState();
      return true;
    }
    if (error_) {  // stop on the broken chapter; the next turn goes past it
      s.spine = i;
      words_.clear();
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
  words_.clear();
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

  // Where each word landed, measured the way the renderer placed it.
  for (uint16_t r = 0; r < page.runCount; ++r) {
    const PageTextRun& run = page.runs[r];
    int32_t pen = run.x;
    uint32_t i = 0, prev = 0;
    bool inWord = false;
    while (i < run.len) {
      const uint32_t start = i;
      const uint32_t cp = decode(run.text, run.len, i);
      if (prev) pen += s.fonts.kerning(prev, cp, run.sizePx, run.styleFlags);
      const int32_t next = pen + s.fonts.advance(cp, run.sizePx, run.styleFlags);
      if (cp == ' ' || cp == 0xA0) {
        inWord = false;
      } else {
        if (!inWord) {
          Word w;
          w.x0 = pen;
          w.baseline = run.baselineY;
          w.sizePx = run.sizePx;
          words_.push_back(w);
          inWord = true;
        }
        words_.back().text.append(run.text + start, i - start);
        words_.back().x1 = next;
      }
      pen = next;
      prev = cp;
    }
  }
  matchHighlights();

  for (size_t i = 0; i < words_.size(); ++i) {
    const Word& w = words_[i];
    if (!w.highlight) continue;
    int to = w.x1;  // carry the line under the space to the next marked word
    if (i + 1 < words_.size() && words_[i + 1].highlight == w.highlight && words_[i + 1].baseline == w.baseline) {
      to = words_[i + 1].x0;
    }
    paint(framebuffer, width, height, widthBytes, w.x0, w.baseline + 5, to - w.x0, 3, false);
  }
  if (selFrom_ >= 0 && selTo_ < static_cast<int>(words_.size())) {
    for (int i = selFrom_; i <= selTo_; ++i) {
      const Word& w = words_[i];
      int to = w.x1;
      if (i < selTo_ && words_[i + 1].baseline == w.baseline) to = words_[i + 1].x0;
      paint(framebuffer, width, height, widthBytes, w.x0, w.baseline - w.sizePx * 4 / 5, to - w.x0,
            w.sizePx * 11 / 10, true);
    }
  }

  if (page.imageCount && s.source.open()) {
    PageRenderer::renderImages(page, s.source, s.epub.zip(), s.work, target);
    s.source.close();
  }
}

// ---------- contents and jumping ----------

int EpubReader::tocCount() const { return s_ && !s_->isText ? static_cast<int>(s_->epub.tocCount()) : 0; }
const char* EpubReader::tocTitle(int i) const { return i >= 0 && i < tocCount() ? s_->epub.tocEntry(i)->title : ""; }
int EpubReader::tocDepth(int i) const { return i >= 0 && i < tocCount() ? s_->epub.tocEntry(i)->depth : 0; }

namespace {
int spineOf(const Book& book, const char* href) {
  for (size_t i = 0; i < book.spineCount(); ++i) {
    if (!strcmp(book.spineItem(i)->href, href)) return static_cast<int>(i);
  }
  return -1;
}
}  // namespace

int EpubReader::tocCurrent() const {
  int best = -1, bestSpine = -1;
  for (int i = 0; i < tocCount(); ++i) {
    const int spine = spineOf(s_->epub, s_->epub.tocEntry(i)->href);
    if (spine >= 0 && spine <= s_->spine && spine > bestSpine) {
      best = i;
      bestSpine = spine;
    }
  }
  return best;
}

// Opens the page holding character `at` of chapter `spine`.
void EpubReader::goTo(int spine, uint32_t at) {
  State& s = *s_;
  clearSelection();
  const int from = s.spine;
  const uint32_t page = s.page;
  error_ = nullptr;
  if (loadChapter(spine)) {
    s.page = s.pages.pageForChar(at);
    savePosition();
    refreshPageState();
    return;
  }
  if (error_) {
    s.spine = spine;
    words_.clear();
    return;
  }
  if (from >= 0 && loadChapter(from)) s.page = page;
}

void EpubReader::goToc(int i) {
  if (i < 0 || i >= tocCount()) return;
  const TocEntry* entry = s_->epub.tocEntry(i);
  const int spine = spineOf(s_->epub, entry->href);
  if (spine < 0) return;
  goTo(spine, 0);
  uint32_t at = 0;
  if (!error_ && s_->spine == spine && entry->fragment &&
      s_->pages.charForAnchor(ZipCatalog::hashPath(entry->fragment), &at)) {
    s_->page = s_->pages.pageForChar(at);
    savePosition();
    refreshPageState();
  }
}

void EpubReader::goPercent(int percent) {
  if (!s_ || !s_->totalBytes) return;
  State& s = *s_;
  const uint64_t want = s.totalBytes * std::min(std::max(percent, 0), 100) / 100;
  int spine = 0;
  uint64_t before = 0, size = s.totalBytes;
  if (!s.isText) {
    for (size_t i = 0; i < s.epub.spineCount(); ++i) {
      const ZipEntry* entry = s.epub.zip().find(s.epub.spineItem(i)->href);
      if (!entry || !entry->uncompressedSize) continue;
      spine = static_cast<int>(i);
      size = entry->uncompressedSize;
      if (before + size > want) break;
      before += size;
    }
    if (before > want) before = want;
  }
  goTo(spine, 0);
  if (!error_ && s.spine == spine && size) {
    const uint64_t page = std::min<uint64_t>((want - before) * s.pages.pageCount() / size, s.pages.pageCount() - 1);
    s.page = static_cast<uint32_t>(page);
    savePosition();
    refreshPageState();
  }
}

void EpubReader::goMark(const Mark& mark) {
  if (!s_) return;
  if (mark.spine >= 0 && mark.spine < (s_->isText ? 1 : static_cast<int>(s_->epub.spineCount()))) {
    goTo(mark.spine, mark.at);
  }
}

// ---------- bookmarks and highlights ----------

std::vector<Mark> EpubReader::marks(const char* kind) const {
  return s_ ? loadMarks(s_->file, kind) : std::vector<Mark>{};
}

void EpubReader::removeMark(const char* kind, uint32_t id) {
  if (!s_) return;
  std::vector<Mark> all = loadMarks(s_->file, kind);
  all.erase(std::remove_if(all.begin(), all.end(), [id](const Mark& m) { return m.id == id; }), all.end());
  saveMarks(s_->file, kind, all);
  if (!strcmp(kind, kHighlights)) {
    outboxRemove(id);  // not sent yet: it never will be
    for (Word& w : words_) {
      if (w.highlight == id) w.highlight = 0;
    }
  }
  refreshPageState();
}

// Whether a bookmark falls on the open page.
void EpubReader::refreshPageState() {
  bookmarked_ = false;
  if (!s_ || s_->spine < 0 || error_) return;
  State& s = *s_;
  const uint32_t from = s.pages.charStart(s.page);
  const uint32_t to = s.page + 1 < s.pages.pageCount() ? s.pages.charStart(s.page + 1) : UINT32_MAX;
  for (const Mark& m : loadMarks(s.file, kBookmarks)) {
    if (m.spine == s.spine && m.at >= from && m.at < to) bookmarked_ = true;
  }
}

namespace {
uint32_t newId() {
  static uint32_t last = 0;
  const time_t now = time(nullptr);
  uint32_t id = now > 1700000000 ? static_cast<uint32_t>(now) : static_cast<uint32_t>(esp_random() % 1000000000u);
  if (id <= last && now > 1700000000) id = last + 1;
  return last = id ? id : 1;
}
}  // namespace

void EpubReader::toggleBookmark() {
  if (!s_ || s_->spine < 0 || error_) return;
  State& s = *s_;
  std::vector<Mark> all = loadMarks(s.file, kBookmarks);
  if (bookmarked_) {
    const uint32_t from = s.pages.charStart(s.page);
    const uint32_t to = s.page + 1 < s.pages.pageCount() ? s.pages.charStart(s.page + 1) : UINT32_MAX;
    all.erase(std::remove_if(all.begin(), all.end(),
                             [&](const Mark& m) { return m.spine == s.spine && m.at >= from && m.at < to; }),
              all.end());
  } else {
    Mark m;
    m.spine = s.spine;
    m.at = s.pages.charStart(s.page);
    m.id = newId();
    for (size_t i = 0; i < words_.size() && m.text.size() < 60; ++i) m.text += words_[i].text + " ";
    if (m.text.empty()) m.text = "(picture)";
    all.push_back(m);
    std::sort(all.begin(), all.end(), [](const Mark& a, const Mark& b) {
      return a.spine != b.spine ? a.spine < b.spine : a.at < b.at;
    });
  }
  saveMarks(s.file, kBookmarks, all);
  refreshPageState();
}

int EpubReader::wordAt(int x, int y) const {
  int best = -1, bestDistance = 40;  // a touch just beside a word still counts
  for (size_t i = 0; i < words_.size(); ++i) {
    const Word& w = words_[i];
    const int top = w.baseline - w.sizePx, bottom = w.baseline + w.sizePx / 3;
    const int dx = x < w.x0 ? w.x0 - x : x > w.x1 ? x - w.x1 : 0;
    const int dy = y < top ? top - y : y > bottom ? y - bottom : 0;
    if (dx + dy * 2 < bestDistance) {
      bestDistance = dx + dy * 2;
      best = static_cast<int>(i);
    }
  }
  return best;
}

// The words as running text: line breaks become spaces, and a word the layout
// split across two lines is put back together.
std::string EpubReader::textOf(int from, int to) const {
  std::string out;
  for (int i = from; i <= to; ++i) {
    const Word& w = words_[i];
    if (i > from) {
      const Word& before = words_[i - 1];
      const bool sameLine = w.baseline == before.baseline;
      if (!sameLine && !out.empty() && out.back() == '-') {
        std::string joined;
        size_t head = out.size() - 1;
        while (head && isalpha(static_cast<unsigned char>(out[head - 1]))) head--;
        joined = out.substr(head, out.size() - 1 - head);
        const size_t split = joined.size();
        for (size_t c = 0; c < w.text.size() && isalpha(static_cast<unsigned char>(w.text[c])); ++c) joined += w.text[c];
        uint8_t at[16];
        const uint8_t n = s_->hyphenator.ready()
                              ? s_->hyphenator.breakPositions(joined.c_str(), joined.size(), at, sizeof at)
                              : 0;
        for (uint8_t k = 0; k < n; ++k) {
          if (at[k] == split) {  // the layout's hyphen, not the author's
            out.pop_back();
            break;
          }
        }
      } else if (!sameLine || w.x0 - before.x1 > 2) {
        out += ' ';
      }
    }
    out += w.text;
  }
  return out;
}

bool EpubReader::select(int x, int y) {
  const int i = wordAt(x, y);
  if (i < 0) return false;
  const auto breaks = [this](int a) {  // does a sentence or block end after word a?
    const Word& w = words_[a];
    const Word& next = words_[a + 1];
    return endsSentence(w.text) || next.sizePx != w.sizePx || next.baseline - w.baseline > w.sizePx * 2;
  };
  selFrom_ = selTo_ = i;
  while (selFrom_ > 0 && !breaks(selFrom_ - 1)) selFrom_--;
  while (selTo_ + 1 < static_cast<int>(words_.size()) && !breaks(selTo_)) selTo_++;
  return true;
}

bool EpubReader::selectTo(int x, int y) {
  const int i = wordAt(x, y);
  if (i < 0 || selFrom_ < 0) return false;
  if (i < selFrom_) selFrom_ = i;
  else selTo_ = i;
  return true;
}

bool EpubReader::saveSelection() {
  if (!s_ || s_->spine < 0 || selFrom_ < 0 || selTo_ >= static_cast<int>(words_.size())) return false;
  State& s = *s_;
  Mark m;
  m.spine = s.spine;
  m.at = s.pages.charStart(s.page);
  m.id = newId();
  m.text = textOf(selFrom_, selTo_);
  if (m.text.size() > kMaxHighlight) {
    size_t n = kMaxHighlight;
    while (n && (m.text[n] & 0xC0) == 0x80) n--;
    m.text.resize(n);
  }
  std::vector<Mark> all = loadMarks(s.file, kHighlights);
  all.push_back(m);
  if (!saveMarks(s.file, kHighlights, all)) return false;

  JsonDocument doc;
  doc["t"] = "highlight";
  doc["id"] = m.id;
  doc["title"] = s.title;
  doc["author"] = s.author;
  doc["cat"] = s.isText ? "articles" : "books";
  doc["text"] = m.text;
  const time_t now = time(nullptr);
  if (now > 1700000000) doc["at"] = static_cast<uint32_t>(now);
  std::string line;
  serializeJson(doc, line);
  outboxAdd(line);
  clearSelection();
  return true;
}

// Finds each highlight's letters on this page; one that began on the page before
// or runs on to the next is matched by the part that is here.
void EpubReader::matchHighlights() {
  State& s = *s_;
  std::string page;
  std::vector<uint16_t> owner;
  for (size_t i = 0; i < words_.size(); ++i) {
    for (char c : letters(words_[i].text)) {
      page += c;
      owner.push_back(static_cast<uint16_t>(i));
    }
  }
  if (page.empty()) return;
  const uint32_t start = s.pages.charStart(s.page);
  for (const Mark& m : loadMarks(s.file, kHighlights)) {
    if (m.spine != s.spine) continue;
    const long apart = static_cast<long>(m.at) - static_cast<long>(start);
    if (apart > 8000 || apart < -8000) continue;
    const std::string h = letters(m.text);
    if (h.empty()) continue;
    size_t from = page.find(h), to = from == std::string::npos ? 0 : from + h.size();
    if (from == std::string::npos) {
      constexpr size_t kLeast = 12;
      if (h.find(page) != std::string::npos) {
        from = 0;
        to = page.size();
      } else {
        for (size_t n = std::min(h.size() - 1, page.size()); n >= kLeast; --n) {
          if (!page.compare(page.size() - n, n, h, 0, n)) {  // starts here
            from = page.size() - n;
            to = page.size();
            break;
          }
          if (!page.compare(0, n, h, h.size() - n, n)) {  // ends here
            from = 0;
            to = n;
            break;
          }
        }
      }
    }
    if (from == std::string::npos) continue;
    for (size_t i = from; i < to; ++i) words_[owner[i]].highlight = m.id;
  }
}

uint32_t EpubReader::highlightAt(int x, int y) const {
  const int i = wordAt(x, y);
  return i < 0 ? 0 : words_[i].highlight;
}

}  // namespace companion
