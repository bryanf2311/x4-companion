// X4 Companion OS for the Xteink X4 Pro.
//   Launcher: Books, Status, Light, plus apps pushed from the phone.
//   Apps: list (tap a row to send an event to the phone), text, status.
//   Books: .txt / .md files in /books on the SD card. Works without a phone.
//
// Controls:
//   Left / Right button : move selection, previous / next page, dimmer / brighter
//   Tap a row           : open it
//   Tap a page          : left half = previous page, right half = next page
//   Home pad            : launcher
//   Swipe right         : back one level
//   Tap the header arrow: back one level
//   Power click         : sleep (wake with the power button); in the menu: pick the item
//   Power hold          : menu with Restart / Power off / Cancel
//
// Input and drawing are decoupled. Two tasks turn the buttons and the touch panel
// into queued events, so nothing is lost while the panel refreshes. The loop handles
// every queued event, then draws once. drawIfDirty() is the only place that draws, and
// it always requests a panel refresh: a FreeInkApp frame that was not invalidated is
// rendered to memory but never reaches the glass.

#include <Arduino.h>
#include <BatteryMonitor.h>
#include <EInkDisplay.h>
#include <FreeInkApp.h>
#include <FreeInkUIDisplayTarget.h>
#include <InputManager.h>
#include <PowerManager.h>
#include <SDCardManager.h>
#include <XteinkDetect.h>
#include <FrontlightManager.h>
#include <driver/gpio.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "ble_link.h"
#include "fonts.h"
#include "icons.h"
#include "model.h"
#include "pager.h"
#include "protocol.h"
#include "text.h"

SET_LOOP_TASK_STACK_SIZE(24 * 1024);

using namespace companion;
using App = freeink::ui::FreeInkApp<32, 16>;
using freeink::ui::ActionId;
using freeink::ui::Color;
using freeink::ui::Paint;
using freeink::ui::Rect;
using freeink::ui::TextAlign;
using freeink::ui::TextStyle;

namespace {

#ifndef COMPANION_VERSION
#define COMPANION_VERSION "0.2.6"
#endif

enum : ActionId { ActionSelect = 1 };

// Font slots of the display target.
enum : freeink::ui::FontId { FontSmall, FontBody, FontTitle, FontReader, FontHuge };

enum class View : uint8_t { Launcher, Books, Book, AppList, AppText, AppStatus, SysStatus, PowerMenu, Light, Off };

constexpr int kMaxBooks = 24;
constexpr int kBookLen = 48;
constexpr int kMaxEntries = kMaxApps + 3;  // built-ins (Books, Status, Light) + apps

struct Entry {
  char id[kIdLen];
  char title[kTitleLen];
  char sub[40];
  Kind kind;  // None for built-ins
};

// Reader state. Used for books (SD file) and for text apps (RAM body).
struct Pager {
  TextSource src;
  char path[80];          // SD path for books
  char progressPath[96];  // saved position for books
  bool saveProgress = false;
  char title[kTitleLen];
  size_t total = 0;
  size_t starts[kMaxPages];  // start offset of each page visited
  int idx = 0;               // current page in starts[]
  int known = 0;             // valid entries in starts[]
  size_t next = 0;           // start of the page after the current one
  char text[kPageCap];
};

EInkDisplay display(12, 11, 13, 18, 14, 6);
InputManager buttons;
BatteryMonitor battery;
App* app = nullptr;

View view = View::Launcher;
int sel = 0;
char appId[kIdLen] = {};
char bookNames[kMaxBooks][kBookLen];
int bookCount = 0;
char bookFile[kBookLen] = {};
Pager pager;
int listTop = 0;         // first row on screen
bool moreBelow = false;  // rows after the last one drawn (set while drawing)
bool dirty = true;       // the screen no longer matches the state
bool viewChanged = true; // ... because another screen is open
uint32_t viewShownAt = 0;  // when the current screen reached the panel
int fastRefreshes = 0;     // since the last full refresh
bool sdOk = false;
int batteryPct = -1;
uint32_t lastBatteryMs = 0;
char bootReason[24] = "unknown";
char lastDisconnect[40] = "none yet";

// Power menu (hold the power button).
constexpr uint32_t kMenuHoldMs = 700;
constexpr int kPowerMenuCount = 3;  // Restart, Power off, Cancel
View menuReturnView = View::Launcher;
int menuReturnSel = 0;
int menuReturnTop = 0;
uint32_t openAppSeq = 0;  // update number of the app on screen

// Frontlight (cool GPIO8 / warm GPIO9 via LEDC on the X4 Pro).
FrontlightManager frontlight;
uint8_t lightPct = 30;

// Everything that changes what is on screen calls one of these two.
void redraw() { dirty = true; }

void setView(View v) {
  view = v;
  listTop = 0;
  viewChanged = true;
  dirty = true;
}

// ---------- input events ----------

enum class Input : uint8_t { Left, Right, PowerClick, PowerHold, Home, Tap, SwipeRight };

struct InputEvent {
  Input type;
  uint32_t at;     // millis() when it happened
  float x = 0, y = 0;  // Tap: normalized panel position
};

QueueHandle_t inputQueue = nullptr;
SemaphoreHandle_t i2cLock = nullptr;  // the touch panel and the battery gauge share one bus

// Presses since boot, shown on Status.
volatile uint32_t leftPresses = 0;
volatile uint32_t rightPresses = 0;
volatile uint32_t homePresses = 0;
volatile uint32_t powerPresses = 0;

void postInput(Input type, float x = 0, float y = 0) {
  const InputEvent ev{type, millis(), x, y};
  xQueueSend(inputQueue, &ev, 0);
}

// Left = GPIO0, Right = GPIO7, Power = GPIO3. All three read LOW when pressed.
constexpr int kPinLeft = 0;
constexpr int kPinRight = 7;
constexpr int kPinPower = 3;
constexpr uint32_t kKeyDebounceMs = 20;

void keyTask(void*) {
  constexpr int kPower = 2;
  const int pins[3] = {kPinLeft, kPinRight, kPinPower};
  bool stable[3] = {};
  bool candidate[3] = {};
  uint32_t since[3] = {};
  uint32_t powerAt = 0;
  bool holdSent = false;
  for (;;) {
    const uint32_t now = millis();
    for (int i = 0; i < 3; ++i) {
      const bool pressed = digitalRead(pins[i]) == LOW;
      if (pressed != candidate[i]) {
        candidate[i] = pressed;
        since[i] = now;
      } else if (pressed != stable[i] && now - since[i] >= kKeyDebounceMs) {
        stable[i] = pressed;
        if (i == kPower) {
          if (pressed) {
            powerPresses = powerPresses + 1;
            powerAt = now;
            holdSent = false;
          } else if (!holdSent) {
            postInput(Input::PowerClick);
          }
        } else if (pressed) {
          if (i == 0) leftPresses = leftPresses + 1;
          else rightPresses = rightPresses + 1;
          postInput(i == 0 ? Input::Left : Input::Right);
        }
      }
    }
    if (stable[kPower] && !holdSent && now - powerAt >= kMenuHoldMs) {
      holdSent = true;
      postInput(Input::PowerHold);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// Owns `buttons`: polls the touch panel for taps, right swipes and the home pad.
void touchTask(void*) {
  bool tracking = false;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  for (;;) {
    xSemaphoreTake(i2cLock, portMAX_DELAY);
    buttons.update();
    xSemaphoreGive(i2cLock);
    float x = 0, y = 0;
    if (buttons.wasHomeKeyPressed()) {
      homePresses = homePresses + 1;
      postInput(Input::Home);
    }
    if (buttons.wasTouchPressedAt(x, y)) {
      tracking = true;
      x0 = x1 = x;
      y0 = y1 = y;
    }
    if (tracking && buttons.isTouchHeldAt(x, y)) {
      x1 = x;
      y1 = y;
    }
    if (tracking && buttons.wasTouchReleased()) {
      tracking = false;
      const auto a = freeink::ui::touchToLogical(app->device(), x0, y0);
      const auto b = freeink::ui::touchToLogical(app->device(), x1, y1);
      const int dx = b.x - a.x, dy = b.y - a.y;
      if (dx > app->device().width / 4 && dx > 2 * abs(dy)) postInput(Input::SwipeRight);
      else if (buttons.wasTouchTap(x, y)) postInput(Input::Tap, x, y);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void adjustLight(int delta) {
  int v = static_cast<int>(lightPct) + delta;
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  lightPct = static_cast<uint8_t>(v);
  frontlight.setBrightness(lightPct);
  redraw();
}

// ---------- helpers ----------

const char* resetText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "other";
  }
}

void disconnectText(int reason, char* buf, size_t cap) {
  // NimBLE reports HCI reasons as 0x200 + code.
  switch (reason & 0xFF) {
    case 0x08: copyStr(buf, "link timeout", cap); break;
    case 0x13: copyStr(buf, "phone closed", cap); break;
    case 0x16: copyStr(buf, "closed by X4", cap); break;
    case 0x3E: copyStr(buf, "not established", cap); break;
    default: snprintf(buf, cap, "code 0x%02x", reason); break;
  }
}

bool endsWithCI(const char* s, const char* suffix) {
  size_t n = strlen(s), m = strlen(suffix);
  if (n < m) return false;
  for (size_t i = 0; i < m; ++i) {
    if (tolower(static_cast<unsigned char>(s[n - m + i])) != tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

// Book file name without the extension, for display.
void bookTitle(const char* file, char* out, size_t cap) {
  copyDisplay(out, file, cap);
  if (char* dot = strrchr(out, '.')) *dot = '\0';
  for (char* c = out; *c; ++c) {
    if (*c == '_') *c = ' ';
  }
}

void refreshBattery() {
  uint16_t pct = 0;
  if (i2cLock) xSemaphoreTake(i2cLock, portMAX_DELAY);
  batteryPct = battery.readPercentageChecked(pct) ? static_cast<int>(pct) : -1;
  if (i2cLock) xSemaphoreGive(i2cLock);
  lastBatteryMs = millis();
}

void refreshBooks() {
  bookCount = 0;
  if (!sdOk) return;
  FsFile dir = SdMan.open("/books", O_RDONLY);
  if (!dir) return;
  for (FsFile f = dir.openNextFile(); f && bookCount < kMaxBooks; f = dir.openNextFile()) {
    char name[kBookLen] = {};
    bool isDir = f.isDirectory();
    size_t got = f.getName(name, sizeof name);
    f.close();
    if (isDir || got == 0 || name[0] == '.') continue;
    if (!(endsWithCI(name, ".txt") || endsWithCI(name, ".md"))) continue;
    copyStr(bookNames[bookCount], name, kBookLen);
    bookCount++;
  }
  dir.close();
}

void sendLine(const char* text) { bleSend(text); }

void sendHello() {
  char line[220];
  snprintf(line, sizeof line,
           "{\"t\":\"hello\",\"fw\":\"%s\",\"reset\":\"%s\",\"batt\":%d,\"sd\":%s,\"books\":%d}\n",
           COMPANION_VERSION, bootReason, batteryPct, sdOk ? "true" : "false", bookCount);
  sendLine(line);
}

void sendEvent(const char* app, const char* item) {
  char line[160];
  snprintf(line, sizeof line, "{\"t\":\"event\",\"app\":\"%s\",\"item\":\"%s\"}\n", app, item);
  sendLine(line);
}

// ---------- reader ----------

void saveProgress() {
  if (!pager.saveProgress || !sdOk) return;
  FsFile f = SdMan.open(pager.progressPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return;
  char num[24];
  int n = snprintf(num, sizeof num, "%lu", static_cast<unsigned long>(pager.starts[pager.idx]));
  f.write(num, n);
  f.close();
}

size_t loadProgress(const char* path) {
  if (!sdOk) return 0;
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return 0;
  char num[24] = {};
  int n = f.read(num, sizeof num - 1);
  f.close();
  return n > 0 ? static_cast<size_t>(strtoul(num, nullptr, 10)) : 0;
}

// Reader page geometry on the 480x800 portrait frame.
constexpr int kReaderTop = 72;
constexpr int kReaderBottom = 40;
constexpr int kReaderMargin = 26;
constexpr int kReaderPitch = 39;  // px per line

int readerAdvance(uint32_t cp) {
  if (cp < kReaderFont.first || cp > kReaderFont.last) return 0;
  return kReaderFont.glyphs[cp - kReaderFont.first].xAdvance;
}

PageLayout readerLayout() {
  PageLayout l;
  l.width = app->device().width - 2 * kReaderMargin;
  l.lines = (app->device().height - kReaderTop - kReaderBottom) / kReaderPitch;
  l.advance = readerAdvance;
  return l;
}

void pagerLoad() {
  if (!readPage(pager.src, pager.starts[pager.idx], readerLayout(), pager.text, sizeof pager.text, pager.next)) {
    pager.next = pager.total;
  }
}

void pagerStart(size_t offset) {
  pager.idx = 0;
  pager.known = 1;
  pager.starts[0] = offset;
  pagerLoad();
}

void pagerNext() {
  if (pager.next >= pager.total) return;
  if (pager.idx + 1 < pager.known) {
    pager.idx++;
  } else {
    if (pager.known >= static_cast<int>(kMaxPages)) {  // forget the oldest half
      const int keep = pager.known / 2;
      memmove(pager.starts, pager.starts + pager.known - keep, keep * sizeof pager.starts[0]);
      pager.known = keep;
    }
    pager.starts[pager.known] = pager.next;
    pager.idx = pager.known;
    pager.known++;
  }
  pagerLoad();
  saveProgress();
  redraw();
}

void pagerPrev() {
  if (pager.idx > 0) {
    pager.idx--;
    pagerLoad();
  } else {  // a book reopened at its saved position has no page history yet
    if (pager.starts[0] == 0) return;
    pagerStart(previousPage(pager.src, pager.starts[0], readerLayout()));
  }
  saveProgress();
  redraw();
}

void openBook(int index) {
  if (index < 0 || index >= bookCount) return;
  copyStr(bookFile, bookNames[index], kBookLen);
  snprintf(pager.path, sizeof pager.path, "/books/%s", bookFile);
  snprintf(pager.progressPath, sizeof pager.progressPath, "/books/.pos/%s.pos", bookFile);
  pager.src = TextSource{};
  pager.src.path = pager.path;
  pager.total = sourceSize(pager.src);
  pager.saveProgress = true;
  bookTitle(bookFile, pager.title, kTitleLen);
  size_t start = loadProgress(pager.progressPath);
  if (start >= pager.total) start = 0;
  pagerStart(start);
  setView(View::Book);
  sel = index;
}

// ---------- app navigation ----------

void openTextApp(const AppSlot& a) {
  pager.src = TextSource{};
  pager.src.mem = a.body;
  pager.src.memLen = a.bodyLen;
  pager.total = a.bodyLen;
  pager.saveProgress = false;
  copyStr(pager.title, a.title, kTitleLen);
  pagerStart(0);
  openAppSeq = a.seq;
  setView(View::AppText);
}

bool openAppById(const char* id) {
  AppSlot* a = gApps.find(id);
  if (!a) return false;
  copyStr(appId, id, kIdLen);
  sel = 0;
  switch (a->kind) {
    case Kind::List: setView(View::AppList); break;
    case Kind::Text: openTextApp(*a); break;
    case Kind::Status: setView(View::AppStatus); break;
    default: return false;
  }
  return true;
}

int buildLauncher(Entry* out, int cap) {
  int n = 0;
  if (n < cap) {
    copyStr(out[n].id, "books", kIdLen);
    copyStr(out[n].title, "Books", kTitleLen);
    if (sdOk) snprintf(out[n].sub, sizeof out[n].sub, "%d on SD card", bookCount);
    else copyStr(out[n].sub, "no SD card", sizeof out[n].sub);
    out[n].kind = Kind::None;
    n++;
  }
  if (n < cap) {
    copyStr(out[n].id, "status", kIdLen);
    copyStr(out[n].title, "Status", kTitleLen);
    copyStr(out[n].sub, "firmware, battery, connection", sizeof out[n].sub);
    out[n].kind = Kind::None;
    n++;
  }
  if (n < cap) {
    copyStr(out[n].id, "light", kIdLen);
    copyStr(out[n].title, "Light", kTitleLen);
    snprintf(out[n].sub, sizeof out[n].sub, "brightness %d%%", lightPct);
    out[n].kind = Kind::None;
    n++;
  }
  AppSlot* apps[kMaxApps];
  int m = gApps.ordered(apps, kMaxApps);
  for (int i = 0; i < m && n < cap; ++i) {
    AppSlot* a = apps[i];
    copyStr(out[n].id, a->id, kIdLen);
    copyStr(out[n].title, a->title, kTitleLen);
    switch (a->kind) {
      case Kind::List: snprintf(out[n].sub, sizeof out[n].sub, "%d items", a->itemCount); break;
      case Kind::Text: copyStr(out[n].sub, "message", sizeof out[n].sub); break;
      case Kind::Status: copyStr(out[n].sub, "status", sizeof out[n].sub); break;
      default: copyStr(out[n].sub, "", sizeof out[n].sub); break;
    }
    out[n].kind = a->kind;
    n++;
  }
  return n;
}

int launcherCount() {
  Entry e[kMaxEntries];
  return buildLauncher(e, kMaxEntries);
}

int currentListCount() {
  switch (view) {
    case View::Launcher: return launcherCount();
    case View::Books: return bookCount;
    case View::PowerMenu: return kPowerMenuCount;
    case View::AppList: {
      AppSlot* a = gApps.find(appId);
      return a ? a->itemCount : 0;
    }
    default: return 0;
  }
}

void openEntry(const Entry& e) {
  if (!strcmp(e.id, "books")) {
    refreshBooks();
    setView(View::Books);
    sel = 0;
    return;
  }
  if (!strcmp(e.id, "status")) {
    refreshBattery();
    setView(View::SysStatus);
    sel = 0;
    return;
  }
  if (!strcmp(e.id, "light")) {
    setView(View::Light);
    sel = 0;
    return;
  }
  openAppById(e.id);
}

// The open app may have been removed or replaced: keep the screen consistent.
void checkOpenApp() {
  if (view != View::AppList && view != View::AppText && view != View::AppStatus) return;
  AppSlot* a = gApps.find(appId);
  const Kind want = view == View::AppList ? Kind::List : view == View::AppText ? Kind::Text : Kind::Status;
  if (!a) {
    setView(View::Launcher);
    sel = 0;
  } else if (a->kind != want) {
    openAppById(a->id);
  } else if (view == View::AppText && a->seq != openAppSeq) {
    openTextApp(*a);
  }
}

void goBack() {
  switch (view) {
    case View::PowerMenu:
      setView(menuReturnView);
      sel = menuReturnSel;
      listTop = menuReturnTop;
      checkOpenApp();
      return;
    case View::Book: {
      const int book = sel;
      setView(View::Books);
      sel = book < bookCount ? book : 0;
      return;
    }
    case View::Launcher:
    case View::Off: return;
    default:
      setView(View::Launcher);
      sel = 0;
      return;
  }
}

void goHome() {
  if (view == View::Launcher) return;
  setView(View::Launcher);
  sel = 0;
}

// The app `changedId` was added, updated or removed.
void afterModelChange(const char* changedId) {
  const bool open = !strcmp(changedId, appId);
  checkOpenApp();
  const int count = currentListCount();
  if (count > 0 && sel >= count && view != View::Book) sel = count - 1;
  if (view == View::Launcher || (open && (view == View::AppList || view == View::AppStatus))) redraw();
}

// ---------- drawing ----------

constexpr int kMargin = 20;
constexpr int kHeaderHeight = 84;
constexpr int kRowHeight = 73;
constexpr int kRowGap = 10;

void text(App::ScreenType& screen, Rect r, const char* s, freeink::ui::FontId font, TextAlign align = TextAlign::Left,
          Color color = Color::Black, int lines = 1) {
  TextStyle style;
  style.font = font;
  style.align = align;
  style.color = color;
  style.maxLines = static_cast<uint8_t>(lines);
  screen.target().text(r, s, style);
}

int textWidth(App::ScreenType& screen, const char* s, freeink::ui::FontId font) {
  TextStyle style;
  style.font = font;
  return screen.target().measureText(font, s, style).width;
}

Rect rect(int x, int y, int w, int h) { return freeink::ui::makeRect(x, y, w, h); }

void icon(App::ScreenType& screen, const uint8_t* bits, int cx, int cy, Color color) {
  freeink::ui::BitmapRef ref;
  ref.data = bits;
  ref.width = ref.height = kIconPx;
  screen.target().bitmap(rect(cx - kIconPx / 2, cy - kIconPx / 2, kIconPx, kIconPx), ref,
                         freeink::ui::BitmapMode::Center, Paint::solid(color));
}

int screenWidth() { return app->device().width; }
int screenHeight() { return app->device().height; }

// Title band. `back` draws the back arrow; `right` is a short note on the right.
void drawHeader(App::ScreenType& screen, const char* title, const char* right, bool back = true) {
  int x = kMargin;
  if (back) {
    icon(screen, kIconChevronLeft, x + 12, kHeaderHeight / 2, Color::Black);
    x += 38;
  }
  int rightWidth = 0;
  if (right && *right) {
    rightWidth = textWidth(screen, right, FontSmall) + 12;
    text(screen, rect(screenWidth() - kMargin - rightWidth, 0, rightWidth, kHeaderHeight), right, FontSmall,
         TextAlign::Right);
  }
  text(screen, rect(x, 0, screenWidth() - kMargin - rightWidth - x, kHeaderHeight), title, FontTitle);
  screen.target().fill(rect(kMargin, kHeaderHeight - 3, screenWidth() - 2 * kMargin, 3), Paint::solid(Color::Black));
}

void drawBattery(App::ScreenType& screen, int right, int cy) {
  if (batteryPct < 0) return;
  char label[8];
  snprintf(label, sizeof label, "%d%%", batteryPct);
  const Rect body = rect(right - 42, cy - 10, 38, 20);
  screen.target().stroke(body, Paint::solid(Color::Black), 2, 5);
  screen.target().fill(rect(right - 4, cy - 4, 4, 8), Paint::solid(Color::Black));
  const int fill = (body.width - 8) * (batteryPct > 100 ? 100 : batteryPct) / 100;
  if (fill > 0) screen.target().fill(rect(body.x + 4, body.y + 4, fill, 12), Paint::solid(Color::Black));
  text(screen, rect(right - 122, cy - 14, 72, 28), label, FontSmall, TextAlign::Right);
}

struct Card {
  const char* title = "";
  const char* sub = nullptr;
  const uint8_t* icon = nullptr;
};

// Rounded cards, one per row. The selected card is black. Keeps `sel` in view.
template <typename GetCard>
void drawCards(App::ScreenType& screen, int count, int top, GetCard&& card) {
  const int footer = 40;
  const int visible = (screenHeight() - top - footer + kRowGap) / (kRowHeight + kRowGap);
  if (sel < listTop) listTop = sel;
  if (sel >= listTop + visible) listTop = sel - visible + 1;
  if (listTop > count - visible) listTop = count > visible ? count - visible : 0;

  int y = top;
  for (int i = listTop; i < count && i < listTop + visible; ++i, y += kRowHeight + kRowGap) {
    const Card c = card(i);
    const bool on = i == sel;
    const Color ink = on ? Color::White : Color::Black;
    const Rect r = rect(kMargin, y, screenWidth() - 2 * kMargin, kRowHeight);
    if (on) screen.target().fill(r, Paint::solid(Color::Black), 16);
    else screen.target().stroke(r, Paint::solid(Color::Black), 2, 16);
    int x = r.x + 18;
    if (c.icon) {
      const Rect tile = rect(r.x + 12, y + 12, 50, 50);
      screen.target().fill(tile, Paint::solid(ink), 12);
      icon(screen, c.icon, tile.x + 25, tile.y + 25, on ? Color::Black : Color::White);
      x = tile.x + 50 + 16;
    }
    const int w = r.right() - 16 - x;
    if (c.sub && *c.sub) {
      text(screen, rect(x, y + 6, w, 34), c.title, FontBody, TextAlign::Left, ink);
      text(screen, rect(x, y + 39, w, 28), c.sub, FontSmall, TextAlign::Left, ink);
    } else {
      text(screen, rect(x, y, w, kRowHeight), c.title, FontBody, TextAlign::Left, ink);
    }
    screen.frame().hit(r, ActionSelect, static_cast<int16_t>(i));
  }
  if (count > visible) {
    char note[40];
    const int last = listTop + visible < count ? listTop + visible : count;
    snprintf(note, sizeof note, "%d-%d of %d", listTop + 1, last, count);
    text(screen, rect(kMargin, screenHeight() - footer, screenWidth() - 2 * kMargin, footer - 6), note, FontSmall,
         TextAlign::Center);
  }
}

// Centered icon with a short message.
void drawNotice(App::ScreenType& screen, const uint8_t* bits, const char* title, const char* message) {
  const int cx = screenWidth() / 2;
  const int y = screenHeight() / 2 - 120;
  screen.target().fill(rect(cx - 40, y, 80, 80), Paint::solid(Color::Black), 20);
  icon(screen, bits, cx, y + 40, Color::White);
  text(screen, rect(kMargin, y + 96, screenWidth() - 2 * kMargin, 40), title, FontBody, TextAlign::Center);
  const int width = screenWidth() - 96;
  const int lines = textWidth(screen, message, FontSmall) <= width ? 1 : 5;
  text(screen, rect(48, y + 138, width, 28 * lines), message, FontSmall, TextAlign::Center, Color::Black, lines);
}

void drawRemoved(App::ScreenType& screen) {
  drawNotice(screen, kIconX, "App removed", "Press the home pad to go to the launcher.");
}

void renderLauncher(App::ScreenType& screen) {
  text(screen, rect(kMargin, 8, 330, 48), "X4 Companion", FontTitle);
  const bool linked = bleConnected();
  const Rect dot = rect(kMargin + 2, 67, 14, 14);
  if (linked) screen.target().fill(dot, Paint::solid(Color::Black), 7);
  else screen.target().stroke(dot, Paint::solid(Color::Black), 2, 7);
  text(screen, rect(kMargin + 26, 60, 300, 28), linked ? "Phone connected" : "Phone not connected", FontSmall);
  drawBattery(screen, screenWidth() - kMargin, 34);

  static Entry entries[kMaxEntries];
  const int n = buildLauncher(entries, kMaxEntries);
  drawCards(screen, n, 108, [&](int i) {
    const Entry& e = entries[i];
    Card c;
    c.title = e.title;
    c.sub = e.sub;
    switch (e.kind) {
      case Kind::List: c.icon = kIconList; break;
      case Kind::Text: c.icon = kIconMessageSquareText; break;
      case Kind::Status: c.icon = kIconGauge; break;
      default: c.icon = i == 0 ? kIconBookOpen : i == 1 ? kIconActivity : kIconSun; break;
    }
    return c;
  });
}

void renderBooks(App::ScreenType& screen) {
  char note[16];
  snprintf(note, sizeof note, "%d", bookCount);
  drawHeader(screen, "Books", bookCount ? note : nullptr);
  if (bookCount == 0) {
    drawNotice(screen, kIconBookOpen, sdOk ? "No books yet" : "No SD card",
               sdOk ? "Send a .txt or .md file from the phone app, or copy one into /books on the SD card."
                    : "Insert an SD card and restart.");
    return;
  }
  static char title[kBookLen];
  drawCards(screen, bookCount, kHeaderHeight + 16, [&](int i) {
    bookTitle(bookNames[i], title, sizeof title);
    Card c;
    c.title = title;
    c.icon = kIconFileText;
    return c;
  });
}

void renderPager(App::ScreenType& screen) {
  const int right = screenWidth() - kReaderMargin;
  icon(screen, kIconChevronLeft, kReaderMargin + 4, 32, Color::Black);
  char note[12];
  const int pct = pager.total == 0 || pager.next >= pager.total
                      ? 100
                      : static_cast<int>(static_cast<uint64_t>(pager.next) * 100 / pager.total);
  snprintf(note, sizeof note, "%d%%", pct);
  text(screen, rect(right - 70, 18, 70, 28), note, FontSmall, TextAlign::Right);
  text(screen, rect(kReaderMargin + 28, 18, right - 80 - kReaderMargin - 28, 28), pager.title, FontSmall);

  int y = kReaderTop;
  char line[256];
  for (const char* p = pager.text; *p;) {
    const char* end = strchr(p, '\n');
    const size_t len = end ? static_cast<size_t>(end - p) : strlen(p);
    const size_t n = len < sizeof line ? len : sizeof line - 1;
    memcpy(line, p, n);
    line[n] = '\0';
    text(screen, rect(kReaderMargin, y, right - kReaderMargin + 1, kReaderFont.yAdvance), line, FontReader);
    y += kReaderPitch;
    p += end ? len + 1 : len;
  }

  const int bar = screenHeight() - 18;
  screen.target().fill(rect(kReaderMargin, bar + 1, right - kReaderMargin, 2), Paint::solid(Color::Black));
  screen.target().fill(rect(kReaderMargin, bar - 1, (right - kReaderMargin) * pct / 100, 6),
                       Paint::solid(Color::Black), 3);
}

void renderAppList(App::ScreenType& screen) {
  AppSlot* a = gApps.find(appId);
  if (!a) return drawRemoved(screen);
  drawHeader(screen, a->title, nullptr);
  if (a->itemCount == 0) return drawNotice(screen, kIconList, "Nothing here yet", "Sync from the phone app.");
  drawCards(screen, a->itemCount, kHeaderHeight + 16, [&](int i) {
    Card c;
    c.title = a->items[i].label;
    c.sub = a->items[i].sub;
    return c;
  });
}

// Key / value rows. A pair too wide for one line is stacked, and long values wrap.
void drawRows(App::ScreenType& screen, const Row* rows, int count) {
  const int width = screenWidth() - 2 * kMargin;
  int y = kHeaderHeight + 6;
  int i = listTop;
  for (; i < count; ++i) {
    const int valueWidth = textWidth(screen, rows[i].value, FontBody);
    const bool stacked = textWidth(screen, rows[i].key, FontSmall) + 20 + valueWidth > width;
    const int valueLines = valueWidth > width ? 2 : 1;
    const int h = stacked ? 46 + 34 * valueLines : 58;
    if (y + h > screenHeight() - 12) break;
    if (stacked) {
      text(screen, rect(kMargin, y + 6, width, 28), rows[i].key, FontSmall);
      text(screen, rect(kMargin, y + 36, width, 34 * valueLines), rows[i].value, FontBody, TextAlign::Left, Color::Black,
           valueLines);
    } else {
      text(screen, rect(kMargin, y, width, h), rows[i].key, FontSmall);
      text(screen, rect(kMargin, y, width, h), rows[i].value, FontBody, TextAlign::Right);
    }
    y += h;
    if (i + 1 < count) screen.target().fill(rect(kMargin, y - 1, width, 1), Paint::solid(Color::Black));
  }
  moreBelow = i < count;
}

void renderAppStatus(App::ScreenType& screen) {
  AppSlot* a = gApps.find(appId);
  if (!a) return drawRemoved(screen);
  drawHeader(screen, a->title, nullptr);
  if (a->rowCount == 0) return drawNotice(screen, kIconGauge, "Nothing here yet", "Sync from the phone app.");
  drawRows(screen, a->rows, a->rowCount);
}

void renderSysStatus(App::ScreenType& screen) {
  Row rows[9];
  int n = 0;
  const auto add = [&](const char* key, const char* value) {
    copyStr(rows[n].key, key, kKeyLen);
    copyStr(rows[n].value, value, kValLen);
    n++;
  };
  char v[64];
  add("Firmware", COMPANION_VERSION);
  if (batteryPct >= 0) snprintf(v, sizeof v, "%d%%", batteryPct);
  else copyStr(v, "unknown", sizeof v);
  add("Battery", v);
  add("Phone", bleConnected() ? "connected" : "not connected");
  add("Last disconnect", lastDisconnect);
  add("SD card", sdOk ? "ready" : "not found");
  snprintf(v, sizeof v, "%d", bookCount);
  add("Books", v);
  snprintf(v, sizeof v, "%d%%", lightPct);
  add("Light", v);
  snprintf(v, sizeof v, "L %lu   R %lu   H %lu   P %lu", static_cast<unsigned long>(leftPresses),
           static_cast<unsigned long>(rightPresses), static_cast<unsigned long>(homePresses),
           static_cast<unsigned long>(powerPresses));
  add("Presses", v);
  add("Boot reset", bootReason);
  drawHeader(screen, "Status", nullptr);
  drawRows(screen, rows, n);
}

void renderPowerMenu(App::ScreenType& screen) {
  static const Card kCards[kPowerMenuCount] = {
      {"Restart", "Reboot the X4", kIconRotateCcw},
      {"Power off", "On USB power it sleeps instead", kIconPower},
      {"Cancel", "Go back", kIconX},
  };
  drawHeader(screen, "Power", nullptr);
  drawCards(screen, kPowerMenuCount, kHeaderHeight + 16, [&](int i) { return kCards[i]; });
  text(screen, rect(kMargin, screenHeight() - 90, screenWidth() - 2 * kMargin, 60),
       "Left / Right to choose, then click power.\nOr tap an item.", FontSmall, TextAlign::Center, Color::Black, 2);
}

void renderLight(App::ScreenType& screen) {
  drawHeader(screen, "Light", nullptr);
  char pct[8];
  snprintf(pct, sizeof pct, "%d%%", lightPct);
  icon(screen, kIconSun, screenWidth() / 2, 210, Color::Black);
  text(screen, rect(0, 240, screenWidth(), 160), pct, FontHuge, TextAlign::Center);

  const Rect track = rect(40, 440, screenWidth() - 80, 36);
  screen.target().stroke(track, Paint::solid(Color::Black), 3, 18);
  const int fill = (track.width - 12) * lightPct / 100;
  if (fill > 0) screen.target().fill(rect(track.x + 6, track.y + 6, fill, track.height - 12), Paint::solid(Color::Black), 12);

  text(screen, rect(40, 496, 200, 28), "Left: dimmer", FontSmall);
  text(screen, rect(screenWidth() - 240, 496, 200, 28), "Right: brighter", FontSmall, TextAlign::Right);
}

void screenFn(App::ScreenType& screen, void*) {
  switch (view) {
    case View::Launcher: renderLauncher(screen); break;
    case View::Books: renderBooks(screen); break;
    case View::Book:
    case View::AppText: renderPager(screen); break;
    case View::AppList: renderAppList(screen); break;
    case View::AppStatus: renderAppStatus(screen); break;
    case View::SysStatus: renderSysStatus(screen); break;
    case View::PowerMenu: renderPowerMenu(screen); break;
    case View::Light: renderLight(screen); break;
    case View::Off:
      drawNotice(screen, kIconPower, "Powered off", "Press the power button to start.");
      break;
  }
}

// The only place that draws. Most updates are fast; a full refresh clears ghosting
// after a while, but only when the whole page changes anyway.
constexpr int kFullEvery = 10;

void drawIfDirty() {
  if (!dirty) return;
  dirty = false;
  const bool wholePage = viewChanged || view == View::Book || view == View::AppText;
  const bool full = wholePage && fastRefreshes >= kFullEvery;
  app->invalidate(full ? freeink::ui::RefreshHint::Full : freeink::ui::RefreshHint::Fast);
  app->render();
  const auto hint = app->lastRenderRefreshHint();
  freeink::ui::present(display, hint);
  fastRefreshes = hint == freeink::ui::RefreshHint::Full ? 0 : fastRefreshes + 1;
  if (viewChanged) {
    viewChanged = false;
    viewShownAt = millis();
  }
}

// ---------- power ----------

// Keep the power latch (BoardConfig power.latch0, GPIO1 on the X4 Pro) asserted
// through deep sleep. Without an armed hold the pad floats after sleep isolates it.
void holdLatchForSleep() {
  const int8_t latch = BoardConfig::ACTIVE.power.latch0;
  if (latch < 0) return;
  const auto g = static_cast<gpio_num_t>(latch);
  gpio_hold_dis(g);
  pinMode(latch, OUTPUT);
  digitalWrite(latch, HIGH);
  gpio_hold_en(g);
}

// Deep sleep until the power button is pressed again. Does not return.
[[noreturn]] void enterSleep(bool keepLatch) {
  xSemaphoreTake(i2cLock, portMAX_DELAY);  // stops touchTask for good
  frontlight.prepareForDeepSleep();
  buttons.prepareForDeepSleep();
  display.deepSleep();
  if (keepLatch) holdLatchForSleep();
  freeink::PowerManager::powerDownRailsForSleep();
  freeink::PowerManager::deepSleepUntilPowerButton();
  esp_restart();  // unreachable; deepSleepUntilPowerButton does not return
}

// Releases the power latch. Battery-powered, the rail drops immediately.
// On USB power the device stays up, so fall back to sleep.
[[noreturn]] void powerOff() {
  setView(View::Off);  // e-ink keeps the last picture, so don't leave the menu on it
  drawIfDirty();
  BoardConfig::driveReleasingHold(BoardConfig::ACTIVE.power.latch0, LOW);
  delay(500);
  enterSleep(/*keepLatch=*/false);
}

void openPowerMenu() {
  if (view == View::PowerMenu) return;
  menuReturnView = view;
  menuReturnSel = sel;
  menuReturnTop = listTop;
  setView(View::PowerMenu);
  sel = 0;
}

// ---------- input ----------

// Opens or runs row `i` of the current list.
void activate(int i) {
  if (i < 0 || i >= currentListCount()) return;
  if (sel != i) {
    sel = i;
    redraw();
  }
  switch (view) {
    case View::PowerMenu:
      if (i == 0) esp_restart();  // setup() re-asserts the power latch
      else if (i == 1) powerOff();
      else goBack();
      break;
    case View::Launcher: {
      Entry entries[kMaxEntries];
      const int n = buildLauncher(entries, kMaxEntries);
      if (i < n) openEntry(entries[i]);
      break;
    }
    case View::Books: openBook(i); break;
    case View::AppList:
      if (AppSlot* a = gApps.find(appId)) sendEvent(appId, a->items[i].id);
      break;
    default: break;
  }
}

void onSelect(const freeink::ui::ActionEvent& ev, void*) {
  app->clearTapFlash();
  activate(ev.value);
}

void move(int delta) {
  switch (view) {
    case View::Light: adjustLight(delta * 10); return;
    case View::Book:
    case View::AppText:
      if (delta < 0) pagerPrev();
      else pagerNext();
      return;
    case View::SysStatus: redraw(); return;  // shows the press counters
    case View::AppStatus:
      if ((delta < 0 && listTop > 0) || (delta > 0 && moreBelow)) {
        listTop += delta;
        redraw();
      }
      return;
    default: break;
  }
  const int next = sel + delta;
  if (next < 0 || next >= currentListCount()) return;
  sel = next;
  redraw();
}

void handleTap(float nx, float ny) {
  const freeink::ui::Point p = freeink::ui::touchToLogical(app->device(), nx, ny);
  if (view != View::Launcher && p.y < kHeaderHeight && p.x < screenWidth() / 3) {
    goBack();  // the header arrow
  } else if (view == View::Book || view == View::AppText) {
    if (p.x < screenWidth() / 2) pagerPrev();
    else pagerNext();
  } else {
    freeink::ui::InputSnapshot snap;
    snap.touchReleased = true;
    snap.touchX = p.x;
    snap.touchY = p.y;
    app->route(snap);  // runs onSelect() when a row was hit
  }
}

void handleInput(const InputEvent& ev) {
  // Made while another screen was still showing, so not meant for this one.
  const bool stale = viewChanged || static_cast<int32_t>(ev.at - viewShownAt) < 0;
  switch (ev.type) {
    case Input::Home: goHome(); break;
    case Input::PowerHold: openPowerMenu(); break;
    case Input::PowerClick:
      if (view != View::PowerMenu) enterSleep(/*keepLatch=*/true);
      if (!stale) activate(sel);
      break;
    case Input::Left: if (!stale) move(-1); break;
    case Input::Right: if (!stale) move(1); break;
    case Input::SwipeRight: if (!stale) goBack(); break;
    case Input::Tap: if (!stale) handleTap(ev.x, ev.y); break;
  }
}

// ---------- BLE commands ----------

// The phone connected or disconnected.
void linkChanged() {
  if (view == View::Launcher || view == View::SysStatus) redraw();
}

void handleIncoming() {
  static Line line;
  while (bleTakeLine(line)) {
    Result r;
    handleLine(line, r);
    if (r.reply[0]) sendLine(r.reply);
    if (r.wantHello) sendHello();
    if (r.changed) afterModelChange(r.changedId);
    if (r.hasOpen) openAppById(r.openId);
    if (r.filesChanged) {
      refreshBooks();
      if (view == View::Books && sel >= bookCount) sel = 0;
      if (view == View::Launcher || view == View::Books || view == View::SysStatus) redraw();
    }
  }
}

}  // namespace

// ---------- Arduino entry points ----------

void setup() {
  // Must be first: without the power latch asserted, releasing the power button cuts power.
  BoardConfig::holdPowerRails();
  freeink::PowerManager::waitForPowerButtonRelease();  // a wake press must not count as a new click

  Serial.begin(115200);
  copyStr(bootReason, resetText(esp_reset_reason()), sizeof bootReason);
  Serial.printf("X4 Companion %s, boot reset: %s\n", COMPANION_VERSION, bootReason);

  freeink::applyXteinkDisplayController();  // SSD1677 / UC8179 / UC8279 detected at boot
  display.begin();
  buttons.begin();
  pinMode(kPinLeft, INPUT_PULLUP);
  pinMode(kPinRight, INPUT_PULLUP);
  pinMode(kPinPower, INPUT_PULLUP);
  frontlight.begin();
  frontlight.setBrightness(lightPct);

  sdOk = SdMan.begin();
  if (sdOk) {
    SdMan.ensureDirectoryExists("/books");
    SdMan.ensureDirectoryExists("/books/.pos");
    refreshBooks();
  }
  refreshBattery();

  static freeink::ui::DisplayTarget target(display.getFrameBuffer(), display.getDisplayWidth(),
                                           display.getDisplayHeight(), display.getDisplayWidthBytes());
  target.setFont(FontSmall, kSmallFont);
  target.setFont(FontBody, kBodyFont);
  target.setFont(FontTitle, kTitleFont);
  target.setFont(FontReader, kReaderFont);
  target.setFont(FontHuge, kHugeFont);
  static App appInstance(target, target.deviceContext());
  app = &appInstance;
  app->setClearColor(freeink::ui::Color::White);
  app->setScreen(screenFn, nullptr);
  app->on(ActionSelect, onSelect, nullptr);

  if (!bleStart("X4 Companion")) Serial.println("BLE start failed");

  inputQueue = xQueueCreate(16, sizeof(InputEvent));
  i2cLock = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(keyTask, "keys", 4096, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(touchTask, "touch", 6144, nullptr, 2, nullptr, 1);
  Serial.println("ready");
}

void loop() {
  if (bleTakeConnect()) {
    sendHello();
    linkChanged();
  }
  int reason = 0;
  if (bleTakeDisconnect(reason)) {
    disconnectText(reason, lastDisconnect, sizeof lastDisconnect);
    fileTransferReset();
    linkChanged();
  }
  handleIncoming();

  if ((view == View::Launcher || view == View::SysStatus) && millis() - lastBatteryMs > 30000) {
    const int before = batteryPct;
    refreshBattery();
    if (batteryPct != before) redraw();
  }

  InputEvent ev;
  while (xQueueReceive(inputQueue, &ev, 0) == pdTRUE) handleInput(ev);

  drawIfDirty();
  delay(10);
}
