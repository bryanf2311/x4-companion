// X4 Companion OS for the Xteink X4 Pro.
//   Home: the date, the weather and, later, the widgets of installed apps (dashboard.cpp).
//   Apps: Books, Store, Light, Settings, installed .xte apps, pushed screens.
//   Store and firmware updates use Wi-Fi; see APPS.md.
//   Apps: list (tap a row to send an event to the phone), text, status.
//   Books: .txt / .md files in /books on the SD card. Works without a phone.
//
// Controls:
//   Left / Right button : move selection, previous / next page, dimmer / brighter
//   Tap a row           : open it
//   Tap a page          : left half = previous page, right half = next page
//   Home pad            : the dashboard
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
#include <ArduinoJson.h>
#include <BatteryMonitor.h>
#include <EInkDisplay.h>
#include <FreeInkApp.h>
#include <FreeInkUIDisplayTarget.h>
#include <InputManager.h>
#include <PowerManager.h>
#include <SDCardManager.h>
#include <mbedtls/base64.h>
#include <XteinkDetect.h>
#include <FrontlightManager.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <ctime>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "ble_link.h"
#include "bundle.h"
#include "dashboard.h"
#include "draw.h"
#include "fonts.h"
#include "icons.h"
#include "keyboard.h"
#include "luaapp.h"
#include "model.h"
#include "net.h"
#include "notes.h"
#include "pager.h"
#include "protocol.h"
#include "reader.h"
#include "relay.h"
#include "text.h"

SET_LOOP_TASK_STACK_SIZE(24 * 1024);

// A freshly installed update stays on probation until it has run properly; if it
// crashes first, the bootloader goes back to the previous firmware.
extern "C" bool verifyRollbackLater() { return true; }

using namespace companion;
using UiApp = freeink::ui::FreeInkApp<32, 16>;
using freeink::ui::ActionId;
using freeink::ui::Color;
using freeink::ui::Paint;
using freeink::ui::Rect;
using freeink::ui::TextAlign;
using freeink::ui::TextStyle;

namespace {

#ifndef COMPANION_VERSION
#define COMPANION_VERSION "0.5.1"
#endif

enum : ActionId { ActionSelect = 1 };



enum class View : uint8_t { Launcher, Books, Book, AppList, AppText, AppStatus, SysStatus, PowerMenu, Light, Off, Store, Settings, App, Update, Wifi, Keyboard, DeleteApp, Home, Detail, DashSettings, BookMenu, BookList, BookStyle };

constexpr int kMaxBooks = 24;
constexpr int kBookLen = 128;  // EPUBs copied to the card often have long names
constexpr int kBuiltIns = 4;  // Books, Store, Light, Settings
constexpr int kMaxEntries = kBuiltIns + kMaxInstalled + kMaxApps;
constexpr int kBundleIconPx = 48;
constexpr int kBundleIconBytes = kBundleIconPx / 8 * kBundleIconPx;

struct Entry {
  char id[kIdLen];
  char title[kTitleLen];
  char sub[40];
  Kind kind;  // screens pushed from the phone
  bool installed = false;
  const uint8_t* icon = nullptr;
  int iconPx = kIconPx;
};

struct CatalogItem {
  char id[24];
  char name[40];
  char version[12];
  char description[64];
  std::string url;
};

// Reader state. Used for books (SD file) and for text apps (RAM body).
struct Pager {
  TextSource src;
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
UiApp* app = nullptr;

View view = View::Home;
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
View menuReturnView = View::Home;
int menuReturnSel = 0;
int menuReturnTop = 0;
uint32_t openAppSeq = 0;  // update number of the app on screen

// Frontlight (cool GPIO8 / warm GPIO9 via LEDC on the X4 Pro).
FrontlightManager frontlight;
uint8_t lightPct = 30;

// Everything that changes what is on screen calls one of these two.
void redraw() { dirty = true; }

void sendLine(const char* text);
void leaveApp();
bool appOpen = false;  // an installed app is running

void setView(View v) {
  if (appOpen && v != View::App && v != View::PowerMenu) leaveApp();
  view = v;
  listTop = 0;
  viewChanged = true;
  dirty = true;
}

// Installed .xte apps and the one that is running.
AppInfo installed[kMaxInstalled];
uint8_t installedIcons[kMaxInstalled][kBundleIconBytes];
int installedCount = 0;
LuaApp lua;

// Store, updates and the busy screen.
constexpr int kMaxCatalog = 16;
CatalogItem catalog[kMaxCatalog];
int catalogCount = 0;
char storeNote[96] = {};
struct Firmware {
  char version[12];
  size_t size;
  std::string url, signature;
};
Firmware offered{};
char updateNote[96] = {};
const char* busyTitle = nullptr;
char busyText[96] = {};
bool markedValid = false;
extern bool idleAsleep;

// Screen timeout: the X4 sleeps after this long with nothing happening.
constexpr int kTimeouts[] = {1, 2, 5, 10, 30, 0};  // minutes; 0 = never
int timeoutMinutes = 5;
uint32_t lastActivityMs = 0;

// The installed app a long press asked to delete.
char deleteId[24] = {};
char deleteName[40] = {};
constexpr uint32_t kLongPressMs = 700;

// Wi-Fi setup and text entry.
constexpr int kMaxNetworks = 20;
std::vector<Network> networks;
std::string wifiSaved;  // name of the saved network, as of the last scan or join
std::string wifiTarget;
char wifiNote[96] = {};
companion::Keyboard keyboard;
enum class Typing { WifiPassword, StoreAddress, Town } typing = Typing::WifiPassword;
bool tooShort = false;

// Home screen: what it shows and when it was last fetched.
constexpr uint32_t kPhoneWaitMs = 8000;       // time for the iPhone to connect after waking
constexpr uint32_t kDashEveryMs = 3 * 3600000u;  // refresh the weather at most this often while it is showing
constexpr uint32_t kQuietMs = 1500;           // never start fetching under the user's finger
constexpr char kWeatherFile[] = "/brief/weather";
DashSettings dset;
Weather weather;
DashLayout dashShown;
bool dashPending = false;   // fetch as soon as there is a way to
bool dashUpdating = false;
bool dashAsleep = false;
bool fromHome = false;      // the open book or card goes back to Home
uint32_t dashTriedAt = 0;
uint32_t lastInputMs = 0;
std::string dashProblem;
std::string detailText;
char lastBook[kBookLen] = {};
EpubReader epub;  // every book; the pager is for app text

// The reader's menu screens.
enum class BookListKind : uint8_t { Contents, Bookmarks, Highlights, GoTo };
BookListKind bookListKind = BookListKind::Contents;
std::vector<Mark> bookMarks;     // the bookmarks or highlights being listed
int armedMark = -1;              // held down: the next tap deletes it
uint32_t removeHighlight = 0;    // held on the page
ReaderStyle readerStyle;
bool forceFull = false;

bool dashConfigured() { return dset.hasTown(); }
bool homePressedWhileBusy();
bool drawSleepDashboard();

// ---------- input events ----------

enum class Input : uint8_t { Left, Right, PowerClick, PowerHold, Home, Tap, SwipeRight, LongPress };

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
  uint32_t downAt = 0;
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
      downAt = millis();
      x0 = x1 = x;
      y0 = y1 = y;
    }
    if (tracking && buttons.isTouchHeldAt(x, y)) {
      x1 = x;
      y1 = y;
    }
    if (tracking && millis() - downAt >= kLongPressMs && buttons.isTouchHeldAt(x, y)) {
      const auto a = freeink::ui::touchToLogical(app->device(), x0, y0);
      const auto b = freeink::ui::touchToLogical(app->device(), x, y);
      if (abs(b.x - a.x) < 25 && abs(b.y - a.y) < 25) {
        tracking = false;  // so that letting go is not also a tap
        postInput(Input::LongPress, x0, y0);
      }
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
    if (!(endsWithCI(name, ".txt") || endsWithCI(name, ".md") || endsWithCI(name, ".epub"))) continue;
    copyStr(bookNames[bookCount], name, kBookLen);
    bookCount++;
  }
  dir.close();
}

void sendLine(const char* text) { bleSend(text); }

// {"t":<type>,"id":<app>,...}
void sendAppEvent(const char* type, const AppInfo& info) {
  char line[128];
  snprintf(line, sizeof line, "{\"t\":\"%s\",\"id\":\"%s\",\"v\":\"%s\",\"type\":\"%s\"}\n", type, info.id,
           info.version, info.phone ? "phone" : "device");
  sendLine(line);
}

void sendHello() {
  const NetConfig net = netLoad();
  JsonDocument doc;
  doc["t"] = "hello";
  doc["fw"] = COMPANION_VERSION;
  doc["reset"] = bootReason;
  doc["batt"] = batteryPct;
  doc["sd"] = sdOk;
  doc["books"] = bookCount;
  doc["wifi"] = net.ssid;
  doc["store"] = net.store;
  doc["apps"] = installedCount;
  doc["town"] = dset.town;
  std::string line;
  serializeJson(doc, line);
  line += '\n';
  sendLine(line.c_str());
}

void sendEvent(const char* app, const char* item) {
  char line[160];
  snprintf(line, sizeof line, "{\"t\":\"event\",\"app\":\"%s\",\"item\":\"%s\"}\n", app, item);
  sendLine(line);
}

// ---------- reader ----------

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

void showBusy(const char* title, const char* text);
void endBusy();

void epubTurn(int delta) {
  removeHighlight = 0;
  const bool was = epub.selecting();
  epub.clearSelection();
  const bool moved = epub.turn(delta);
  if (busyTitle) endBusy();  // a new chapter had to be laid out
  else if (moved || was) redraw();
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
  redraw();
}

void openBook(int index) {
  if (index < 0 || index >= bookCount) return;
  copyStr(bookFile, bookNames[index], kBookLen);
  if (strcmp(lastBook, bookFile)) {
    copyStr(lastBook, bookFile, kBookLen);
    Preferences p;
    if (p.begin("x4", false)) {
      p.putString("lastbook", lastBook);
      p.end();
    }
  }
  bookTitle(bookFile, pager.title, kTitleLen);
  showBusy("Opening", pager.title);
  removeHighlight = 0;
  epub.setStyle(readerStyle);
  epub.open(bookFile);
  endBusy();
  setView(View::Book);
  sel = index;
}

// ---------- the reader's menu ----------

constexpr int kBookToolbar = 60;  // the strip that holds Cancel and Highlight
int screenWidth();
void drawIfDirty();

void openBookMenu() {
  setView(View::BookMenu);
  sel = 0;
}

void openBookList(BookListKind kind) {
  bookListKind = kind;
  armedMark = -1;
  bookMarks.clear();
  if (kind == BookListKind::Bookmarks) bookMarks = epub.marks(kBookmarks);
  if (kind == BookListKind::Highlights) bookMarks = epub.marks(kHighlights);
  setView(View::BookList);
  sel = kind == BookListKind::Contents ? std::max(0, epub.tocCurrent())
        : kind == BookListKind::GoTo   ? std::min(9, epub.percent() / 10)
                                       : 0;
}

int bookListCount() {
  if (bookListKind == BookListKind::Contents) return epub.tocCount();
  if (bookListKind == BookListKind::GoTo) return 10;
  return static_cast<int>(bookMarks.size());
}

// Highlights go to Readwise through the iPhone, one at a time; the phone answers
// each with hl_ack. Whatever is not acknowledged is sent again next time.
void sendHighlight() {
  std::string line;
  if (sdOk && bleConnected() && outboxFirst(line)) sendLine(line.c_str());
}

void saveReaderStyle() {
  Preferences p;
  if (!p.begin("x4", false)) return;
  p.putInt("rsize", readerStyle.size);
  p.putInt("rspace", readerStyle.spacing);
  p.putInt("rmargin", readerStyle.margins);
  p.putInt("rjust", readerStyle.justify ? 1 : 0);
  p.end();
}

// Lays the open book out again, at the same place.
void reopenBook() {
  showBusy("Books", "Setting the text...");
  epub.setStyle(readerStyle);
  epub.open(bookFile);
  endBusy();
}

void activateBook(int i) {
  if (view == View::BookMenu) {
    if (i == 0) openBookList(BookListKind::Contents);
    else if (i == 1) {
      epub.toggleBookmark();
      setView(View::Book);
    } else if (i == 2) openBookList(BookListKind::Bookmarks);
    else if (i == 3) openBookList(BookListKind::Highlights);
    else if (i == 4) openBookList(BookListKind::GoTo);
    else {
      setView(View::BookStyle);
      sel = 0;
    }
  } else if (view == View::BookStyle) {
    if (i == 0) readerStyle.size = (readerStyle.size + 1) % 5;
    else if (i == 1) readerStyle.spacing = (readerStyle.spacing + 1) % 3;
    else if (i == 2) readerStyle.margins = (readerStyle.margins + 1) % 3;
    else readerStyle.justify = !readerStyle.justify;
    saveReaderStyle();
    reopenBook();
  } else if (view == View::BookList) {
    if (i == armedMark) {
      epub.removeMark(bookListKind == BookListKind::Bookmarks ? kBookmarks : kHighlights, bookMarks[i].id);
      bookMarks.erase(bookMarks.begin() + i);
      armedMark = -1;
      if (sel >= static_cast<int>(bookMarks.size())) sel = std::max(0, static_cast<int>(bookMarks.size()) - 1);
      redraw();
      return;
    }
    if (bookListKind == BookListKind::Contents) epub.goToc(i);
    else if (bookListKind == BookListKind::GoTo) epub.goPercent(i * 10);
    else epub.goMark(bookMarks[i]);
    if (busyTitle) endBusy();
    setView(View::Book);
  }
}

// A touch held on a page: pick out the sentence, or offer to remove a highlight.
void holdOnPage(int x, int y) {
  if (epub.selecting() || removeHighlight || epub.error()) return;
  removeHighlight = epub.highlightAt(x, y);
  if (removeHighlight || epub.select(x, y)) redraw();
}

void tapOnPage(int x, int y) {
  if (epub.selecting() || removeHighlight) {
    if (y < kBookToolbar) {  // the top left was "Cancel", handled as Back
      if (removeHighlight) {
        epub.removeMark(kHighlights, removeHighlight);
        removeHighlight = 0;
      } else if (epub.saveSelection()) {
        redraw();
        drawIfDirty();  // show it before writing to the radio
        sendHighlight();
        return;
      }
    } else if (removeHighlight) {
      removeHighlight = 0;
    } else {
      epub.selectTo(x, y);
    }
    redraw();
    return;
  }
  if (y < kBookToolbar && x > screenWidth() * 2 / 3) {
    epub.toggleBookmark();
    redraw();
  } else if (y >= kBookToolbar && x < screenWidth() / 3) {
    epubTurn(-1);
  } else if (y >= kBookToolbar && x > screenWidth() * 2 / 3) {
    epubTurn(1);
  } else {
    openBookMenu();
  }
}

// ---------- installed apps ----------

void refreshInstalled() {
  installedCount = sdOk ? listInstalled(installed, kMaxInstalled) : 0;
  for (int i = 0; i < installedCount; ++i) {
    memset(installedIcons[i], 0, kBundleIconBytes);
    char path[64];
    snprintf(path, sizeof path, "/apps/%s/icon.bin", installed[i].id);
    if (FsFile f = SdMan.open(path, O_RDONLY)) {
      uint8_t head[4] = {};
      if (f.read(head, 4) == 4 && head[0] == kBundleIconPx && head[2] == kBundleIconPx) {
        f.read(installedIcons[i], kBundleIconBytes);
      }
      f.close();
    }
  }
}

class Host : public LuaHost {
  bool phoneConnected() override { return bleConnected(); }
  void phoneSend(const char* id, const std::string& json) override {
    const std::string line = std::string("{\"t\":\"app_msg\",\"id\":\"") + id + "\",\"data\":" + json + "}\n";
    sendLine(line.c_str());
  }
  bool httpGet(const std::string& url, int& status, std::string& body, std::string& err) override {
    if (!netConnect(err)) return false;
    const bool ok = netGet(url, body, 16 * 1024, status, err);
    netOff();
    return ok;
  }
} host;

void leaveApp() {
  appOpen = false;
  const AppInfo info = lua.info();
  lua.stop();
  lua.takeRedraw();
  sendAppEvent("app_close", info);
}

// Applies what the app asked for during its last callback.
void afterLua() {
  if (!appOpen) return;
  if (lua.wantsExit()) {
    setView(View::Launcher);
    sel = 0;
  } else if (lua.takeRedraw() && view == View::App) {
    redraw();
  }
}

void openInstalled(const char* id) {
  AppInfo info;
  if (!readInstalled(id, info)) return;
  if (appOpen) leaveApp();
  setView(View::App);
  appOpen = true;
  lua.start(info, host);
  sendAppEvent("app_open", info);
  afterLua();
}

// ---------- app navigation ----------

void openTextApp(const AppSlot& a) {
  pager.src = TextSource{};
  pager.src.mem = a.body;
  pager.src.memLen = a.bodyLen;
  pager.total = a.bodyLen;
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
  const auto add = [&](const char* id, const char* title, const uint8_t* icon) -> Entry* {
    if (n >= cap) return nullptr;
    Entry& e = out[n++];
    e = Entry{};
    copyStr(e.id, id, kIdLen);
    copyStr(e.title, title, kTitleLen);
    e.icon = icon;
    return &e;
  };
  if (Entry* e = add("books", "Books", kIconBookOpen)) {
    if (sdOk) snprintf(e->sub, sizeof e->sub, "%d on SD card", bookCount);
    else copyStr(e->sub, "no SD card", sizeof e->sub);
  }
  if (Entry* e = add("store", "Store", kIconList)) copyStr(e->sub, "get apps over Wi-Fi", sizeof e->sub);
  if (Entry* e = add("light", "Light", kIconSun)) snprintf(e->sub, sizeof e->sub, "brightness %d%%", lightPct);
  if (Entry* e = add("settings", "Settings", kIconActivity)) copyStr(e->sub, "status, Wi-Fi, updates", sizeof e->sub);
  for (int i = 0; i < installedCount; ++i) {
    if (Entry* e = add(installed[i].id, installed[i].name, installedIcons[i])) {
      e->installed = true;
      e->iconPx = kBundleIconPx;
      snprintf(e->sub, sizeof e->sub, "version %s", installed[i].version);
    }
  }
  AppSlot* apps[kMaxApps];
  const int m = gApps.ordered(apps, kMaxApps);
  for (int i = 0; i < m; ++i) {
    const AppSlot* a = apps[i];
    const uint8_t* icon = a->kind == Kind::List ? kIconList
                          : a->kind == Kind::Text ? kIconMessageSquareText
                                                  : kIconGauge;
    Entry* e = add(a->id, a->title, icon);
    if (!e) break;
    e->kind = a->kind;
    if (a->kind == Kind::List) snprintf(e->sub, sizeof e->sub, "%d items", a->itemCount);
    else copyStr(e->sub, a->kind == Kind::Text ? "message" : "status", sizeof e->sub);
  }
  return n;
}

int launcherCount() {
  Entry e[kMaxEntries];
  return buildLauncher(e, kMaxEntries);
}

int currentListCount() {
  switch (view) {
    case View::Home: return static_cast<int>(dashShown.cards.size()) + 3;  // cards, Apps, Keep reading, date
    case View::DashSettings: return 4;
    case View::Launcher: return launcherCount();
    case View::Store: return catalogCount;
    case View::Settings: return 6;
    case View::DeleteApp: return 2;
    case View::Wifi: return static_cast<int>(networks.size()) + 1 + (wifiSaved.empty() ? 0 : 1);
    case View::Update: return offered.version[0] ? 2 : 0;
    case View::Books: return bookCount;
    case View::BookMenu: return 6;
    case View::BookStyle: return 4;
    case View::BookList: return bookListCount();
    case View::PowerMenu: return kPowerMenuCount;
    case View::AppList: {
      AppSlot* a = gApps.find(appId);
      return a ? a->itemCount : 0;
    }
    default: return 0;
  }
}

// ---------- store and updates ----------

void drawIfDirty();
void markRunningFirmwareGood();

// Shows a notice before an operation that blocks for a while.
void showBusy(const char* title, const char* text) {
  busyTitle = title;
  copyStr(busyText, text, sizeof busyText);
  viewChanged = true;
  redraw();
  drawIfDirty();
}

void endBusy() {
  busyTitle = nullptr;
  lastActivityMs = millis();
  viewChanged = true;
  redraw();
}

bool newer(const char* a, const char* b) {
  int x[3] = {}, y[3] = {};
  sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; ++i) {
    if (x[i] != y[i]) return x[i] > y[i];
  }
  return false;
}

// Says so when a download is going through the phone, which is slower.
void showRoute(const std::string& message) {
  if (message == "via iPhone") showBusy(busyTitle, "Through your iPhone. Press Home to cancel.");
}

// Connects and reads index.json. On failure `why` says what went wrong.
bool fetchIndex(JsonDocument& doc, std::string& why) {
  const NetConfig net = netLoad();
  if (net.store.empty()) {
    why = "Set the store address in Settings first";
    return false;
  }
  if (!netConnect(why)) return false;
  showRoute(why);
  std::string body;
  int status = 0;
  const bool ok = netGet(net.store + "/index.json", body, 32 * 1024, status, why);
  netOff();
  if (!ok) return false;
  if (status != 200) {
    why = "Store answered " + std::to_string(status);
    return false;
  }
  if (deserializeJson(doc, body)) {
    why = "Store sent an unreadable list";
    return false;
  }
  return true;
}

void loadStore() {
  catalogCount = 0;
  storeNote[0] = '\0';
  showBusy("Store", "Connecting...");
  JsonDocument doc;
  std::string why;
  if (fetchIndex(doc, why)) {
    for (JsonObjectConst a : doc["apps"].as<JsonArrayConst>()) {
      if (catalogCount >= kMaxCatalog) break;
      CatalogItem& c = catalog[catalogCount];
      const char* id = a["id"] | "";
      if (!validAppId(id)) continue;
      copyStr(c.id, id, sizeof c.id);
      copyDisplay(c.name, a["name"] | id, sizeof c.name);
      copyDisplay(c.version, a["version"] | "", sizeof c.version);
      copyDisplay(c.description, a["description"] | "", sizeof c.description);
      c.url = a["url"] | "";
      catalogCount++;
    }
    if (catalogCount == 0) copyStr(storeNote, "The store is empty", sizeof storeNote);
  } else {
    copyDisplay(storeNote, why.c_str(), sizeof storeNote);
  }
  endBusy();
}

// "Install", "Update" or "Installed".
const char* catalogState(const CatalogItem& c) {
  for (int i = 0; i < installedCount; ++i) {
    if (!strcmp(installed[i].id, c.id)) return newer(c.version, installed[i].version) ? "Update" : "Installed";
  }
  return "Install";
}

void installFromStore(int i) {
  if (!sdOk) return;
  const CatalogItem& c = catalog[i];
  if (!strcmp(catalogState(c), "Installed")) {
    openInstalled(c.id);
    return;
  }
  showBusy(c.name, "Downloading...");
  std::string why;
  char err[64] = {};
  bool ok = netConnect(why);
  if (ok) {
    showRoute(why);
    SdMan.ensureDirectoryExists("/apps");
    ok = netDownload(netLoad().store + "/" + c.url, kIncomingBundle, kMaxBundle, why);
    netOff();
  }
  if (ok && !installBundle(kIncomingBundle, err, sizeof err)) {
    ok = false;
    why = err;
  }
  SdMan.remove(kIncomingBundle);
  if (ok) storeNote[0] = '\0';
  else copyDisplay(storeNote, why.c_str(), sizeof storeNote);
  refreshInstalled();
  endBusy();
}

void checkForUpdate() {
  offered = Firmware{};
  showBusy("Firmware update", "Checking...");
  JsonDocument doc;
  std::string why;
  if (fetchIndex(doc, why)) {
    JsonObjectConst f = doc["firmware"];
    const char* version = f["version"] | "";
    if (*version && newer(version, COMPANION_VERSION)) {
      copyStr(offered.version, version, sizeof offered.version);
      offered.size = f["size"] | 0;
      offered.url = f["url"] | "";
      offered.signature = f["signature"] | "";
      updateNote[0] = '\0';
    } else {
      snprintf(updateNote, sizeof updateNote, "Version %s is the newest", COMPANION_VERSION);
    }
  } else {
    copyDisplay(updateNote, why.c_str(), sizeof updateNote);
  }
  endBusy();
}

void updateProgress(int percent) {
  char text[32];
  snprintf(text, sizeof text, "Downloading... %d%%", percent);
  showBusy("Firmware update", text);
}

void installUpdate() {
  uint8_t sig[128];
  size_t sigLen = 0;
  std::string why = "bad signature in the store list";
  showBusy("Firmware update", "Downloading... Keep the X4 on.");
  bool ok = mbedtls_base64_decode(sig, sizeof sig, &sigLen,
                                  reinterpret_cast<const unsigned char*>(offered.signature.data()),
                                  offered.signature.size()) == 0;
  if (ok) ok = netConnect(why);
  if (ok) {
    showRoute(why);
    markRunningFirmwareGood();  // or the new image could not be rolled back to this one
    ok = netFirmware(netLoad().store + "/" + offered.url, offered.size, sig, sigLen, updateProgress, why);
    netOff();
  }
  if (ok) {
    showBusy("Firmware update", "Installed. Restarting...");
    esp_restart();
  }
  copyDisplay(updateNote, why.c_str(), sizeof updateNote);
  offered = Firmware{};
  endBusy();
}

void openUpdate() {
  setView(View::Update);
  sel = 0;
  checkForUpdate();
}

void testWifi() {
  showBusy("Wi-Fi", "Joining...");
  std::string message;
  const bool ok = netConnect(message);
  netOff();
  JsonDocument doc;
  doc["t"] = "wifistate";
  doc["ok"] = ok;
  doc["msg"] = ok ? "Connected, " + message : message;
  std::string line;
  serializeJson(doc, line);
  line += '\n';
  sendLine(line.c_str());
  snprintf(updateNote, sizeof updateNote, "%s", "");
  endBusy();
}

// ---------- home screen data ----------

std::string readSmallFile(const char* path, size_t max) {
  std::string out;
  if (!sdOk) return out;
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return out;
  const size_t n = f.fileSize();
  if (n > 0 && n <= max) {
    out.resize(n);
    if (f.read(&out[0], n) != static_cast<int>(n)) out.clear();
  }
  f.close();
  return out;
}

// Written next to the old file first, so a failure never loses the last good one.
void writeSmallFile(const char* path, const std::string& data) {
  if (!sdOk) return;
  SdMan.ensureDirectoryExists("/brief");
  FsFile f = SdMan.open("/brief/new", O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return;
  const bool ok = f.write(data.data(), data.size()) == data.size();
  f.close();
  if (!ok) return;
  SdMan.remove(path);
  SdMan.rename("/brief/new", path);
}

void loadDashCache() {
  dset = dashLoadSettings();
  weather = Weather{};
  const std::string saved = readSmallFile(kWeatherFile, 4096);
  if (saved.size() > 1) parseWeather(saved.substr(1), saved[0] == 'F', weather);
}

DashView dashView() {
  DashView v;
  v.weather = &weather;
  v.settings = &dset;
  const time_t now = time(nullptr);
  Preferences p;
  if (p.begin("x4", true)) {
    const int offset = p.getInt("tzoff", INT32_MIN);
    p.end();
    if (offset != INT32_MIN && now > 1700000000) {
      v.time.known = true;
      v.time.now = now;
      v.time.offset = offset;
    }
  }
  v.battery = batteryPct;
  v.linked = bleConnected();
  v.updating = dashUpdating;
  v.asleep = dashAsleep;
  if (lastBook[0] && sdOk) {
    char path[144];
    snprintf(path, sizeof path, "/books/%s", lastBook);
    v.hasBook = SdMan.exists(path);
  }
  v.problem = dashProblem.empty() ? nullptr : dashProblem.c_str();
  return v;
}

// A touch or a button press stops an automatic update, which is tried again later.
bool dashInterrupted() { return uxQueueMessagesWaiting(inputQueue) > 0; }

// Joins Wi-Fi or goes through the iPhone, without stalling when neither is near.
bool dashOnline(std::string& why) {
  if (!relayAvailable()) {
    const std::string ssid = netLoad().ssid;
    std::vector<Network> seen;
    std::string err;
    bool here = false;
    if (!ssid.empty() && netScan(seen, err)) {
      for (const auto& n : seen) here = here || n.ssid == ssid;
    }
    if (!here) {
      why = ssid.empty() ? "Set up Wi-Fi, or connect the iPhone." : "No Wi-Fi or iPhone nearby.";
      return false;
    }
  }
  return netConnect(why);
}

bool fetchWeather(std::string& why) {
  std::string body;
  int status = 0;
  if (!netGet(weatherUrl(dset), body, 8 * 1024, status, why)) return false;
  if (status != 200 || !parseWeather(body, dset.fahrenheit, weather)) {
    why = "The weather service did not answer.";
    return false;
  }
  writeSmallFile(kWeatherFile, (dset.fahrenheit ? "F" : "C") + body);
  return true;
}

// Fetches the weather. `manual` cannot be interrupted by a tap.
void refreshDashboard(bool manual) {
  if (!dset.hasTown()) return;
  dashTriedAt = millis();
  dashUpdating = true;
  dashProblem.clear();
  redraw();
  drawIfDirty();
  if (!manual) relayCancelled = dashInterrupted;
  std::string why;
  const bool ok = dashOnline(why) && fetchWeather(why);
  netOff();
  relayCancelled = homePressedWhileBusy;
  dashUpdating = false;
  if (!ok && why == "cancelled" && !manual) dashPending = true;  // try again later
  else dashProblem = ok ? "" : why;
  redraw();
}

void openDashSettings() {
  setView(View::DashSettings);
  sel = 0;
}

void askTown() {
  typing = Typing::Town;
  keyboard.start(dset.town, 60, false, "Find");
  setView(View::Keyboard);
}

void findTown(const std::string& typed) {
  if (typed.find_first_not_of(" ,") == std::string::npos) {
    dset.town.clear();
    dset.lat.clear();
    dset.lon.clear();
    dashSaveSettings(dset);
    weather = Weather{};
    SdMan.remove(kWeatherFile);
    openDashSettings();
    return;
  }
  showBusy("Weather", "Looking up your town...");
  std::string why, body;
  int status = 0;
  bool ok = dashOnline(why);
  if (ok) {
    showRoute(why);
    ok = netGet(geocodeUrl(typed), body, 16 * 1024, status, why);
    if (ok) {
      ok = status == 200 && parseGeocode(body, typed, dset.town, dset.lat, dset.lon);
      if (!ok) why = "No town by that name was found.";
    }
    if (ok) {
      dashSaveSettings(dset);
      weather = Weather{};
      fetchWeather(why);
    }
    netOff();
  }
  if (ok) dashProblem.clear();
  copyDisplay(updateNote, ok ? ("Weather set to " + dset.town).c_str() : why.c_str(), sizeof updateNote);
  setView(View::DashSettings);
  sel = 1;
  endBusy();
}

void openApps() {
  fromHome = false;
  setView(View::Launcher);
  sel = 0;
}

void openDetail() {
  std::string title;
  detailText = dashDetail(dashView(), title);
  pager.src = TextSource{};
  pager.src.mem = detailText.c_str();
  pager.src.memLen = detailText.size();
  pager.total = detailText.size();
  copyStr(pager.title, title.c_str(), kTitleLen);
  pagerStart(0);
  fromHome = true;
  setView(View::Detail);
}

void keepReading() {
  refreshBooks();
  for (int i = 0; i < bookCount; ++i) {
    if (strcmp(bookNames[i], lastBook)) continue;
    openBook(i);
    fromHome = true;
    return;
  }
  redraw();
}

// Index order matches renderHome(): the cards, Apps, Keep reading, the date.
void activateHome(int i) {
  const int cards = static_cast<int>(dashShown.cards.size());
  if (i < cards) openDetail();
  else if (i == cards) openApps();
  else if (i == cards + 1) keepReading();
  else if (dashConfigured()) refreshDashboard(/*manual=*/true);
  else openDashSettings();
}

// ---------- Wi-Fi setup ----------

void scanWifi() {
  wifiSaved = netLoad().ssid;
  showBusy("Wi-Fi", "Looking for networks...");
  std::string err;
  if (netScan(networks, err)) {
    if (networks.size() > kMaxNetworks) networks.resize(kMaxNetworks);
    if (networks.empty()) copyStr(wifiNote, "No networks found (2.4 GHz only)", sizeof wifiNote);
  } else {
    copyDisplay(wifiNote, err.c_str(), sizeof wifiNote);
  }
  sel = 0;
  endBusy();
}

void openWifi() {
  setView(View::Wifi);
  sel = 0;
  wifiNote[0] = '\0';
  networks.clear();
  scanWifi();
}

void askPassword(const std::string& ssid) {
  wifiTarget = ssid;
  tooShort = false;
  typing = Typing::WifiPassword;
  keyboard.start("", 64, true, "Join");
  setView(View::Keyboard);
}

// Saves the network only once it has actually been joined.
void joinWifi(const std::string& ssid, const std::string& pass) {
  showBusy("Wi-Fi", "Joining...");
  std::string message;
  const bool ok = netJoin(ssid, pass, message);
  netOff();
  if (ok) {
    NetConfig net = netLoad();
    net.ssid = ssid;
    net.pass = pass;
    netSave(net);
    wifiSaved = ssid;
  }
  static char name[40];
  copyDisplay(name, ssid.c_str(), sizeof name);
  if (ok) snprintf(wifiNote, sizeof wifiNote, "Connected to %s and saved", name);
  else copyDisplay(wifiNote, message.c_str(), sizeof wifiNote);
  setView(View::Wifi);
  sel = 0;
  endBusy();
}

void chooseNetwork(int i) {
  const int count = static_cast<int>(networks.size());
  wifiNote[0] = '\0';
  if (i == count) return scanWifi();
  if (i > count) {  // forget the saved network
    NetConfig net = netLoad();
    net.ssid.clear();
    net.pass.clear();
    netSave(net);
    wifiSaved.clear();
    copyStr(wifiNote, "Network forgotten", sizeof wifiNote);
    sel = 0;
    redraw();
    return;
  }
  const Network n = networks[i];
  const NetConfig net = netLoad();
  if (n.ssid == net.ssid) {
    joinWifi(n.ssid, net.pass);
    if (!n.open && !strncmp(wifiNote, "Could not", 9)) askPassword(n.ssid);  // it may have changed
  } else if (n.open) {
    joinWifi(n.ssid, "");
  } else {
    askPassword(n.ssid);
  }
}

void editStore() {
  const std::string now = netLoad().store;
  typing = Typing::StoreAddress;
  keyboard.start(now.empty() ? "https://" : now, 200, false, "Save");
  setView(View::Keyboard);
}

void submitKeyboard() {
  const std::string text = keyboard.text();
  if (typing == Typing::Town) return findTown(text);
  if (typing == Typing::WifiPassword) {
    if (text.size() >= 8) return joinWifi(wifiTarget, text);  // WPA needs at least 8
    tooShort = true;
    redraw();
    return;
  }
  NetConfig net = netLoad();
  net.store = text == "https://" ? "" : text;
  while (!net.store.empty() && net.store.back() == '/') net.store.pop_back();
  netSave(net);
  copyStr(updateNote, "Store address saved", sizeof updateNote);
  setView(View::Settings);
  sel = 2;
}

void cycleTimeout() {
  constexpr int n = sizeof kTimeouts / sizeof kTimeouts[0];
  int next = 0;
  for (int i = 0; i < n; ++i) {
    if (kTimeouts[i] == timeoutMinutes) next = (i + 1) % n;
  }
  timeoutMinutes = kTimeouts[next];
  Preferences p;
  if (p.begin("x4", false)) {
    p.putInt("timeout", timeoutMinutes);
    p.end();
  }
  redraw();
}

// ---------- deleting an installed app ----------

void confirmDelete(bool yes) {
  if (yes) {
    uninstallApp(deleteId);
    refreshInstalled();
  }
  setView(View::Launcher);
  sel = 0;
}

void openEntry(const Entry& e) {
  if (e.installed) {
    openInstalled(e.id);
  } else if (e.kind != Kind::None) {
    openAppById(e.id);
  } else if (!strcmp(e.id, "books")) {
    refreshBooks();
    setView(View::Books);
    sel = 0;
  } else if (!strcmp(e.id, "store")) {
    setView(View::Store);
    sel = 0;
    loadStore();
  } else if (!strcmp(e.id, "light")) {
    setView(View::Light);
    sel = 0;
  } else {
    setView(View::Settings);
    sel = 0;
  }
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
    case View::Detail:
      setView(View::Home);
      return;
    case View::BookMenu:
      setView(View::Book);
      return;
    case View::BookList:
    case View::BookStyle: {
      if (view == View::BookList && armedMark >= 0) {
        armedMark = -1;
        redraw();
        return;
      }
      openBookMenu();
      return;
    }
    case View::Book: {
      if (epub.selecting() || removeHighlight) {
        epub.clearSelection();
        removeHighlight = 0;
        redraw();
        return;
      }
      if (fromHome) {
        fromHome = false;
        setView(View::Home);
        return;
      }
      const int book = sel;
      setView(View::Books);
      sel = book < bookCount ? book : 0;
      return;
    }
    case View::Home:
    case View::Off: return;
    case View::Launcher:
      setView(View::Home);
      return;
    case View::DashSettings:
      setView(View::Settings);
      sel = 5;
      return;
    case View::App:
      if (lua.back()) {
        afterLua();
      } else {
        setView(View::Launcher);
        sel = 0;
      }
      return;
    case View::Keyboard:
      if (typing == Typing::Town) return openDashSettings();
      if (typing == Typing::WifiPassword) {
        setView(View::Wifi);
        sel = 0;
        return;
      }
      [[fallthrough]];
    case View::SysStatus:
    case View::Update:
    case View::Wifi:
      setView(View::Settings);
      sel = 0;
      return;
    default:
      setView(View::Launcher);
      sel = 0;
      return;
  }
}

void goHome() {
  if (view == View::Home) return;
  fromHome = false;
  setView(View::Home);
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

constexpr int kRowHeight = 73;
constexpr int kRowGap = 10;

void text(UiApp::ScreenType& screen, Rect r, const char* s, freeink::ui::FontId font, TextAlign align = TextAlign::Left,
          Color color = Color::Black, int lines = 1) {
  drawString(screen.target(), r, s, font, align, color, lines);
}

int textWidth(UiApp::ScreenType& screen, const char* s, freeink::ui::FontId font) {
  return stringWidth(screen.target(), s, font);
}

Rect rect(int x, int y, int w, int h) { return freeink::ui::makeRect(x, y, w, h); }

void icon(UiApp::ScreenType& screen, const uint8_t* bits, int cx, int cy, Color color, int px = kIconPx) {
  drawBits(screen.target(), cx - px / 2, cy - px / 2, px, px, bits, color);
}

int screenWidth() { return app->device().width; }
int screenHeight() { return app->device().height; }

void drawHeader(UiApp::ScreenType& screen, const char* title, const char* right, bool back = true) {
  drawTitleBar(screen.target(), screenWidth(), title, right, back);
}

void drawBattery(UiApp::ScreenType& screen, int right, int cy) {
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
  int iconPx = kIconPx;
};

// Rounded cards, one per row. The selected card is black. Keeps `sel` in view.
template <typename GetCard>
void drawCards(UiApp::ScreenType& screen, int count, int top, GetCard&& card) {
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
      icon(screen, c.icon, tile.x + 25, tile.y + 25, on ? Color::Black : Color::White, c.iconPx);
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
void drawNotice(UiApp::ScreenType& screen, const uint8_t* bits, const char* title, const char* message) {
  const int cx = screenWidth() / 2;
  const int y = screenHeight() / 2 - 120;
  screen.target().fill(rect(cx - 40, y, 80, 80), Paint::solid(Color::Black), 20);
  icon(screen, bits, cx, y + 40, Color::White);
  text(screen, rect(kMargin, y + 96, screenWidth() - 2 * kMargin, 40), title, FontBody, TextAlign::Center);
  const int width = screenWidth() - 96;
  const int lines = textWidth(screen, message, FontSmall) <= width ? 1 : 5;
  text(screen, rect(48, y + 138, width, 28 * lines), message, FontSmall, TextAlign::Center, Color::Black, lines);
}

void drawRemoved(UiApp::ScreenType& screen) {
  drawNotice(screen, kIconX, "App removed", "Press the home pad to go to the launcher.");
}

void renderHome(UiApp::ScreenType& screen) {
  dashShown = drawDashboard(screen.target(), dashView());
  if (dashAsleep) return;
  int i = 0;
  for (const DashCard& c : dashShown.cards) screen.frame().hit(c.rect, ActionSelect, static_cast<int16_t>(i++));
  screen.frame().hit(dashShown.apps, ActionSelect, static_cast<int16_t>(i));
  if (dashShown.reading.width > 0) screen.frame().hit(dashShown.reading, ActionSelect, static_cast<int16_t>(i + 1));
  screen.frame().hit(dashShown.header, ActionSelect, static_cast<int16_t>(i + 2));
}

void renderLauncher(UiApp::ScreenType& screen) {
  drawHeader(screen, "Apps", nullptr);
  drawBattery(screen, screenWidth() - kMargin, 40);
  if (bleConnected()) text(screen, rect(screenWidth() - 300, 26, 150, 28), "iPhone", FontSmall, TextAlign::Right);

  static Entry entries[kMaxEntries];
  const int n = buildLauncher(entries, kMaxEntries);
  drawCards(screen, n, 108, [&](int i) {
    const Entry& e = entries[i];
    Card c;
    c.title = e.title;
    c.sub = e.sub;
    c.icon = e.icon;
    c.iconPx = e.iconPx;
    return c;
  });
}

void renderBooks(UiApp::ScreenType& screen) {
  char note[16];
  snprintf(note, sizeof note, "%d", bookCount);
  drawHeader(screen, "Books", bookCount ? note : nullptr);
  if (bookCount == 0) {
    drawNotice(screen, kIconBookOpen, sdOk ? "No books yet" : "No SD card",
               sdOk ? "Send an EPUB or text file from the phone app, or copy one into /books on the SD card."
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

// The reader's frame: back arrow, title, percentage and progress bar.
void drawReaderChrome(UiApp::ScreenType& screen, const char* title, int pct) {
  const int right = screenWidth() - kReaderMargin;
  icon(screen, kIconChevronLeft, kReaderMargin + 4, 32, Color::Black);
  char note[12];
  snprintf(note, sizeof note, "%d%%", pct);
  text(screen, rect(right - 70, 18, 70, 28), note, FontSmall, TextAlign::Right);
  text(screen, rect(kReaderMargin + 28, 18, right - 80 - kReaderMargin - 28, 28), title, FontSmall);

  const int bar = screenHeight() - 18;
  screen.target().fill(rect(kReaderMargin, bar + 1, right - kReaderMargin, 2), Paint::solid(Color::Black));
  screen.target().fill(rect(kReaderMargin, bar - 1, (right - kReaderMargin) * pct / 100, 6),
                       Paint::solid(Color::Black), 3);
}

void renderPager(UiApp::ScreenType& screen) {
  const int right = screenWidth() - kReaderMargin;
  const int pct = pager.total == 0 || pager.next >= pager.total
                      ? 100
                      : static_cast<int>(static_cast<uint64_t>(pager.next) * 100 / pager.total);
  drawReaderChrome(screen, pager.title, pct);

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
}

void toolbarButton(UiApp::ScreenType& screen, Rect r, const char* label, bool filled) {
  if (filled) screen.target().fill(r, Paint::solid(Color::Black), 12);
  else screen.target().stroke(r, Paint::solid(Color::Black), 2, 12);
  text(screen, r, label, FontSmall, TextAlign::Center, filled ? Color::White : Color::Black);
}

void renderEpub(UiApp::ScreenType& screen) {
  const bool toolbar = epub.selecting() || removeHighlight;
  const char* title = *epub.title() ? epub.title() : pager.title;
  drawReaderChrome(screen, toolbar ? "" : title, epub.percent());
  epub.draw(display.getFrameBuffer(), display.getDisplayWidth(), display.getDisplayHeight(),
            display.getDisplayWidthBytes());
  if (toolbar) {
    screen.target().fill(rect(0, 0, screenWidth(), kBookToolbar - 2), Paint::solid(Color::White));
    toolbarButton(screen, rect(16, 8, 120, 44), "Cancel", false);
    toolbarButton(screen, rect(screenWidth() - 256, 8, 240, 44), removeHighlight ? "Remove highlight" : "Highlight", true);
  } else if (epub.bookmarked()) {  // a ribbon beside the percentage
    const int x = screenWidth() - kReaderMargin - 92;
    screen.target().fill(rect(x, 14, 16, 28), Paint::solid(Color::Black));
    screen.target().fill(rect(x + 5, 36, 6, 6), Paint::solid(Color::White));
  }
  if (epub.error()) drawNotice(screen, kIconBookOpen, "Can't show this", epub.error());
}

void renderBookMenu(UiApp::ScreenType& screen) {
  char note[8];
  snprintf(note, sizeof note, "%d%%", epub.percent());
  drawHeader(screen, "Book", note);
  static char chapter[kTitleLen], marks[32], highlights[48];
  const int at = epub.tocCurrent();
  copyDisplay(chapter, epub.tocCount() == 0 ? "none in this book" : epub.tocTitle(at < 0 ? 0 : at), sizeof chapter);
  snprintf(marks, sizeof marks, "%d saved", static_cast<int>(epub.marks(kBookmarks).size()));
  const int waiting = outboxCount();
  const int saved = static_cast<int>(epub.marks(kHighlights).size());
  if (waiting) snprintf(highlights, sizeof highlights, "%d saved, %d waiting for iPhone", saved, waiting);
  else snprintf(highlights, sizeof highlights, "%d saved", saved);
  drawCards(screen, 6, kHeaderHeight + 16, [&](int i) {
    Card c;
    c.title = i == 0   ? "Contents"
              : i == 1 ? (epub.bookmarked() ? "Remove bookmark" : "Bookmark this page")
              : i == 2 ? "Bookmarks"
              : i == 3 ? "Highlights"
              : i == 4 ? "Go to"
                       : "Text settings";
    c.sub = i == 0 ? chapter : i == 2 ? marks : i == 3 ? highlights : nullptr;
    return c;
  });
}

void renderBookList(UiApp::ScreenType& screen) {
  const char* head = bookListKind == BookListKind::Contents    ? "Contents"
                     : bookListKind == BookListKind::Bookmarks ? "Bookmarks"
                     : bookListKind == BookListKind::Highlights ? "Highlights"
                                                                : "Go to";
  drawHeader(screen, head, nullptr);
  const int count = bookListCount();
  if (count == 0) {
    drawNotice(screen, kIconBookOpen, "Nothing here yet",
               bookListKind == BookListKind::Contents    ? "This book has no table of contents."
               : bookListKind == BookListKind::Bookmarks ? "Tap the top right of a page to bookmark it."
                                                         : "Touch and hold a sentence on a page to highlight it.");
    return;
  }
  static char title[96];
  drawCards(screen, count, kHeaderHeight + 16, [&](int i) {
    Card c;
    if (bookListKind == BookListKind::Contents) {
      const int indent = std::min(epub.tocDepth(i), 3) * 3;
      memset(title, ' ', indent);
      copyDisplay(title + indent, epub.tocTitle(i), sizeof title - indent);
    } else if (bookListKind == BookListKind::GoTo) {
      if (i == 0) copyStr(title, "Start", sizeof title);
      else snprintf(title, sizeof title, "%d%%", i * 10);
    } else {
      copyDisplay(title, bookMarks[i].text.c_str(), sizeof title);
      c.sub = i == armedMark ? "Tap again to delete" : "Hold to delete";
    }
    c.title = title;
    return c;
  });
}

void renderBookStyle(UiApp::ScreenType& screen) {
  drawHeader(screen, "Text settings", nullptr);
  static const char* const sizes[] = {"Extra small", "Small", "Medium", "Large", "Extra large"};
  static const char* const spacing[] = {"Tight", "Normal", "Wide"};
  static const char* const margins[] = {"Narrow", "Normal", "Wide"};
  drawCards(screen, 4, kHeaderHeight + 16, [&](int i) {
    Card c;
    c.title = i == 0 ? "Text size" : i == 1 ? "Line spacing" : i == 2 ? "Margins" : "Alignment";
    c.sub = i == 0   ? sizes[readerStyle.size % 5]
            : i == 1 ? spacing[readerStyle.spacing % 3]
            : i == 2 ? margins[readerStyle.margins % 3]
                     : (readerStyle.justify ? "Justified" : "Left");
    return c;
  });
}

void renderAppList(UiApp::ScreenType& screen) {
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
void drawRows(UiApp::ScreenType& screen, const Row* rows, int count) {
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

void renderAppStatus(UiApp::ScreenType& screen) {
  AppSlot* a = gApps.find(appId);
  if (!a) return drawRemoved(screen);
  drawHeader(screen, a->title, nullptr);
  if (a->rowCount == 0) return drawNotice(screen, kIconGauge, "Nothing here yet", "Sync from the phone app.");
  drawRows(screen, a->rows, a->rowCount);
}

void renderSysStatus(UiApp::ScreenType& screen) {
  Row rows[12];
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
  add("Bluetooth", bleStateText());
  add("Last disconnect", lastDisconnect);
  const NetConfig net = netLoad();
  add("Wi-Fi", net.ssid.empty() ? "not set" : net.ssid.c_str());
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

void renderPowerMenu(UiApp::ScreenType& screen) {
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

void renderLight(UiApp::ScreenType& screen) {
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

void renderStore(UiApp::ScreenType& screen) {
  drawHeader(screen, "Store", nullptr);
  if (catalogCount == 0) {
    return drawNotice(screen, kIconList, "Nothing to show", storeNote[0] ? storeNote : "Press home and try again.");
  }
  static char sub[kMaxCatalog][96];
  int top = kHeaderHeight + 16;
  if (storeNote[0]) {
    text(screen, rect(kMargin, top - 6, screenWidth() - 2 * kMargin, 28), storeNote, FontSmall);
    top += 30;
  }
  drawCards(screen, catalogCount, top, [&](int i) {
    const CatalogItem& c = catalog[i];
    snprintf(sub[i], sizeof sub[i], "%s  %s  %s", catalogState(c), c.version, c.description);
    Card card;
    card.title = c.name;
    card.sub = sub[i];
    return card;
  });
}

void renderSettings(UiApp::ScreenType& screen) {
  drawHeader(screen, "Settings", nullptr);
  static char wifi[64];
  const NetConfig net = netLoad();
  copyDisplay(wifi, net.ssid.empty() ? "not set" : net.ssid.c_str(), sizeof wifi);
  static char store[64];
  const size_t scheme = net.store.find("://");
  copyDisplay(store, net.store.empty() ? "not set" : net.store.c_str() + (scheme == std::string::npos ? 0 : scheme + 3),
              sizeof store);
  static char timeout[48];
  if (timeoutMinutes) snprintf(timeout, sizeof timeout, "sleep after %d minute%s", timeoutMinutes, timeoutMinutes == 1 ? "" : "s");
  else copyStr(timeout, "never sleep", sizeof timeout);
  const Card cards[6] = {
      {"Status", "firmware " COMPANION_VERSION ", battery, buttons", kIconActivity},
      {"Wi-Fi", wifi, kIconGauge},
      {"Store address", store, kIconList},
      {"Screen timeout", timeout, kIconPower},
      {"Firmware update", "check the store", kIconRotateCcw},
      {"Dashboard", "weather and widgets", kIconSun},
  };
  drawCards(screen, 6, kHeaderHeight + 16, [&](int i) { return cards[i]; });
  if (updateNote[0]) {
    text(screen, rect(kMargin, screenHeight() - 90, screenWidth() - 2 * kMargin, 56), updateNote, FontSmall,
         TextAlign::Center, Color::Black, 2);
  }
}

void renderDashSettings(UiApp::ScreenType& screen) {
  drawHeader(screen, "Dashboard", nullptr);
  static char town[64];
  copyDisplay(town, dset.hasTown() ? dset.town.c_str() : "not set", sizeof town);
  const Card cards[4] = {
      {"Update now", "weather", kIconRotateCcw},
      {"Weather town", town, kIconSun},
      {"Temperature", dset.fahrenheit ? "Fahrenheit" : "Celsius", kIconGauge},
      {"While asleep", dset.sleepShowsDash ? "show the dashboard" : "show a plain screen", kIconPower},
  };
  drawCards(screen, 4, kHeaderHeight + 16, [&](int i) { return cards[i]; });
  const char* note = updateNote[0] ? updateNote : dashProblem.c_str();
  if (*note) {
    static char shown[120];
    copyDisplay(shown, note, sizeof shown);
    text(screen, rect(kMargin, screenHeight() - 90, screenWidth() - 2 * kMargin, 56), shown, FontSmall,
         TextAlign::Center, Color::Black, 2);
  }
}

void renderWifi(UiApp::ScreenType& screen) {
  drawHeader(screen, "Wi-Fi", nullptr);
  static char names[kMaxNetworks][40];
  static char subs[kMaxNetworks][48];
  int top = kHeaderHeight + 16;
  if (wifiNote[0]) {
    text(screen, rect(kMargin, top - 8, screenWidth() - 2 * kMargin, 52), wifiNote, FontSmall, TextAlign::Left,
         Color::Black, 2);
    top += 52;
  }
  const int count = static_cast<int>(networks.size());
  drawCards(screen, currentListCount(), top, [&](int i) {
    Card card;
    if (i == count) {
      card.title = "Scan again";
      card.icon = kIconRotateCcw;
    } else if (i > count) {
      card.title = "Forget saved network";
      card.icon = kIconX;
    } else {
      const Network& n = networks[i];
      copyDisplay(names[i], n.ssid.c_str(), sizeof names[i]);
      snprintf(subs[i], sizeof subs[i], "%s%s, %s signal", n.ssid == wifiSaved ? "Saved, " : "",
               n.open ? "open" : "secured", n.rssi > -60 ? "strong" : n.rssi > -72 ? "good" : "weak");
      card.title = names[i];
      card.sub = subs[i];
    }
    return card;
  });
}

void renderKeyboard(UiApp::ScreenType& screen) {
  const bool wifi = typing == Typing::WifiPassword;
  const bool town = typing == Typing::Town;
  drawHeader(screen, wifi ? "Password" : town ? "Weather town" : "Store address", nullptr);
  static char name[40];
  copyDisplay(name, wifiTarget.c_str(), sizeof name);
  text(screen, rect(20, 100, screenWidth() - 40, 40), wifi ? name : town ? "Which town?" : "For apps and updates", FontBody);
  if (town) text(screen, rect(20, 138, screenWidth() - 40, 28), "Or: Austin, Texas", FontSmall);
  if (wifi) text(screen, rect(20, 138, screenWidth() - 40, 28), tooShort ? "Too short: at least 8 characters" : "At least 8 characters",
                     FontSmall);
  keyboard.draw(screen.target());
}

void renderUpdate(UiApp::ScreenType& screen) {
  drawHeader(screen, "Update", nullptr);
  if (!offered.version[0]) return drawNotice(screen, kIconRotateCcw, "No update", updateNote);
  static char title[32];
  snprintf(title, sizeof title, "Install %s", offered.version);
  const Card cards[2] = {{title, "You have " COMPANION_VERSION, kIconRotateCcw}, {"Cancel", "Go back", kIconX}};
  drawCards(screen, 2, kHeaderHeight + 16, [&](int i) { return cards[i]; });
}

void renderApp(UiApp::ScreenType& screen) {
  if (lua.error().empty()) lua.draw(screen.target());
  if (!lua.error().empty()) {
    screen.target().fill(rect(0, 0, screenWidth(), screenHeight()), Paint::solid(Color::White));
    drawHeader(screen, lua.info().name, nullptr);
    static char why[200];
    copyDisplay(why, lua.error().c_str(), sizeof why);
    drawNotice(screen, kIconX, "App stopped", why);
  }
}

void renderDeleteApp(UiApp::ScreenType& screen) {
  drawHeader(screen, "Delete app", nullptr);
  static char title[56];
  snprintf(title, sizeof title, "Delete %s", deleteName);
  const Card cards[2] = {{title, "Removes the app and its saved data", kIconX}, {"Cancel", "Keep it", kIconChevronLeft}};
  drawCards(screen, 2, kHeaderHeight + 16, [&](int i) { return cards[i]; });
}

void screenFn(UiApp::ScreenType& screen, void*) {
  if (busyTitle) return drawNotice(screen, kIconRotateCcw, busyTitle, busyText);
  switch (view) {
    case View::Store: renderStore(screen); break;
    case View::Settings: renderSettings(screen); break;
    case View::Update: renderUpdate(screen); break;
    case View::Wifi: renderWifi(screen); break;
    case View::Keyboard: renderKeyboard(screen); break;
    case View::DeleteApp: renderDeleteApp(screen); break;
    case View::App: renderApp(screen); break;
    case View::Launcher: renderLauncher(screen); break;
    case View::Home: renderHome(screen); break;
    case View::DashSettings: renderDashSettings(screen); break;
    case View::Books: renderBooks(screen); break;
    case View::Book: renderEpub(screen); break;
    case View::BookMenu: renderBookMenu(screen); break;
    case View::BookList: renderBookList(screen); break;
    case View::BookStyle: renderBookStyle(screen); break;
    case View::Detail:
    case View::AppText: renderPager(screen); break;
    case View::AppList: renderAppList(screen); break;
    case View::AppStatus: renderAppStatus(screen); break;
    case View::SysStatus: renderSysStatus(screen); break;
    case View::PowerMenu: renderPowerMenu(screen); break;
    case View::Light: renderLight(screen); break;
    case View::Off:
      if (idleAsleep) drawNotice(screen, kIconPower, "Asleep", "Press the power button to wake.");
      else drawNotice(screen, kIconPower, "Powered off", "Press the power button to start.");
      break;
  }
}

// The only place that draws. Most updates are fast; a full refresh clears ghosting
// after a while, but only when the whole page changes anyway.
constexpr int kFullEvery = 10;

void drawIfDirty() {
  if (!dirty) return;
  dirty = false;
  const bool wholePage = !busyTitle && (viewChanged || view == View::Book || view == View::AppText || view == View::Detail);
  const bool full = forceFull || (wholePage && fastRefreshes >= kFullEvery);
  forceFull = false;
  app->invalidate(full ? freeink::ui::RefreshHint::Full : freeink::ui::RefreshHint::Fast);
  app->render();
  if (appOpen) lua.takeRedraw();  // a redraw asked for while drawing would never end
  const auto hint = app->lastRenderRefreshHint();
  freeink::ui::present(display, hint);
  fastRefreshes = hint == freeink::ui::RefreshHint::Full ? 0 : fastRefreshes + 1;
  if (viewChanged) {
    viewChanged = false;
    viewShownAt = millis();
  }
}

// ---------- power ----------

void markRunningFirmwareGood() {
  if (markedValid) return;
  markedValid = true;
  esp_ota_mark_app_valid_cancel_rollback();
}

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

// E-ink keeps its picture, so this is what the X4 shows while it sleeps. False if
// there is nothing chosen to put there.
bool drawSleepDashboard() {
  if (!dset.sleepShowsDash || !weather.valid) return false;
  if (appOpen) leaveApp();
  busyTitle = nullptr;
  dashAsleep = true;
  dashUpdating = false;
  setView(View::Home);
  forceFull = true;  // it stays up for hours, so no ghosting
  drawIfDirty();
  return true;
}

// Deep sleep until the power button is pressed again. Does not return.
[[noreturn]] void enterSleep(bool keepLatch) {
  markRunningFirmwareGood();  // waking from sleep must not count as a failed start
  if (appOpen) lua.stop();    // lets the app save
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

bool idleAsleep = false;

[[noreturn]] void idleSleep() {
  idleAsleep = true;
  if (appOpen) leaveApp();  // lets the app save and tells the phone
  if (!drawSleepDashboard()) {
    setView(View::Off);
    drawIfDirty();
  }
  enterSleep(/*keepLatch=*/true);
}

[[noreturn]] void buttonSleep() {
  if (!drawSleepDashboard() && !dset.sleepShowsDash) {
    idleAsleep = true;  // a plain screen was asked for, so nothing private stays up
    setView(View::Off);
    drawIfDirty();
  }
  enterSleep(/*keepLatch=*/true);
}

// Home gives up on a download through the phone, which can take minutes.
bool homePressedWhileBusy() {
  InputEvent ev;
  bool home = false;
  while (xQueueReceive(inputQueue, &ev, 0) == pdTRUE) home = home || ev.type == Input::Home;
  return home;
}

void openPowerMenu() {
  if (view == View::PowerMenu) return;
  menuReturnView = view;
  menuReturnSel = sel;
  menuReturnTop = listTop;
  setView(View::PowerMenu);
  sel = 0;
}

void longPress(float nx, float ny) {
  const freeink::ui::Point p = freeink::ui::touchToLogical(app->device(), nx, ny);
  if (view == View::App) {
    lua.hold(p.x, p.y);
    afterLua();
    return;
  }
  if (view == View::Book) return holdOnPage(p.x, p.y);
  const bool markList = view == View::BookList && (bookListKind == BookListKind::Bookmarks ||
                                                   bookListKind == BookListKind::Highlights);
  if (markList) {
    const int top = kHeaderHeight + 16, pitch = kRowHeight + kRowGap;
    if (p.y < top || (p.y - top) % pitch >= kRowHeight) return;
    const int i = listTop + (p.y - top) / pitch;
    if (i >= bookListCount()) return;
    armedMark = sel = i;
    redraw();
    return;
  }
  if (view != View::Launcher) return;
  const int top = 108, pitch = kRowHeight + kRowGap;
  if (p.y < top || (p.y - top) % pitch >= kRowHeight) return;
  const int i = listTop + (p.y - top) / pitch;
  Entry entries[kMaxEntries];
  const int n = buildLauncher(entries, kMaxEntries);
  if (i >= n || !entries[i].installed) return;  // built-ins cannot be deleted
  copyStr(deleteId, entries[i].id, sizeof deleteId);
  copyStr(deleteName, entries[i].title, sizeof deleteName);
  setView(View::DeleteApp);
  sel = 1;  // Cancel
}

// ---------- input ----------

// Opens or runs row `i` of the current list.
void activate(int i) {
  if (i < 0 || i >= currentListCount()) return;
  if (view == View::Home) return activateHome(i);  // nothing is highlighted here
  if (sel != i) {
    sel = i;
    redraw();
  }
  switch (view) {
    case View::PowerMenu:
      if (i == 0) {
        markRunningFirmwareGood();
        if (appOpen) lua.stop();
        esp_restart();  // setup() re-asserts the power latch
      }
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
    case View::BookMenu:
    case View::BookList:
    case View::BookStyle: activateBook(i); break;
    case View::Store: installFromStore(i); break;
    case View::Wifi: chooseNetwork(i); break;
    case View::DeleteApp: confirmDelete(i == 0); break;
    case View::Settings:
      updateNote[0] = '\0';
      if (i == 0) {
        refreshBattery();
        setView(View::SysStatus);
        sel = 0;
      } else if (i == 1) {
        openWifi();
      } else if (i == 2) {
        editStore();
      } else if (i == 3) {
        cycleTimeout();
      } else if (i == 4) {
        openUpdate();
      } else if (i == 5) {
        openDashSettings();
      }
      break;
    case View::DashSettings:
      updateNote[0] = '\0';
      if (i == 0) {
        if (!dashConfigured()) {
          copyStr(updateNote, "Set a town first", sizeof updateNote);
          redraw();
          break;
        }
        setView(View::Home);
        refreshDashboard(/*manual=*/true);
      } else if (i == 1) {
        askTown();
      } else if (i == 2) {
        dset.fahrenheit = !dset.fahrenheit;
        dashSaveSettings(dset);
        dashPending = dset.hasTown();
        redraw();
      } else if (i == 3) {
        dset.sleepShowsDash = !dset.sleepShowsDash;
        dashSaveSettings(dset);
        redraw();
      }
      break;
    case View::Update:
      if (i == 0) installUpdate();
      else goBack();
      break;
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
    case View::App:
      lua.button(delta < 0 ? "left" : "right");
      afterLua();
      return;
    case View::Light: adjustLight(delta * 10); return;
    case View::Home: return;  // the dashboard has nothing to scroll yet
    case View::Book: epubTurn(delta); return;
    case View::Detail:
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
  const int backHeight = view == View::Book ? kBookToolbar : kHeaderHeight;
  if (view != View::Home && p.y < backHeight && p.x < screenWidth() / 3) {
    goBack();  // the header arrow
  } else if (view == View::Keyboard) {
    const auto result = keyboard.tap(p.x, p.y);
    if (result == companion::Keyboard::Result::Submit) submitKeyboard();
    else if (result == companion::Keyboard::Result::Changed) redraw();
  } else if (view == View::App) {
    lua.tap(p.x, p.y);
    afterLua();
  } else if (view == View::Book) {
    tapOnPage(p.x, p.y);
  } else if (view == View::AppText || view == View::Detail) {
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
  lastActivityMs = lastInputMs = millis();
  // Made while another screen was still showing, so not meant for this one.
  const bool stale = viewChanged || static_cast<int32_t>(ev.at - viewShownAt) < 0;
  switch (ev.type) {
    case Input::Home: goHome(); break;
    case Input::PowerHold: openPowerMenu(); break;
    case Input::PowerClick:
      if (view != View::PowerMenu) buttonSleep();
      if (!stale) activate(sel);
      break;
    case Input::Left: if (!stale) move(-1); break;
    case Input::Right: if (!stale) move(1); break;
    case Input::SwipeRight: if (!stale) goBack(); break;
    case Input::Tap: if (!stale) handleTap(ev.x, ev.y); break;
    case Input::LongPress: if (!stale) longPress(ev.x, ev.y); break;
  }
}

// ---------- BLE commands ----------

// The phone connected or disconnected.
void linkChanged() {
  if (view == View::Home || view == View::Launcher || view == View::SysStatus) redraw();
  if (appOpen) {
    if (bleConnected()) sendAppEvent("app_open", lua.info());
    lua.phone(bleConnected());
    afterLua();
  }
}

void appsChanged(const char* removed) {
  if (appOpen && (!*removed || !strcmp(removed, lua.info().id))) {
    AppInfo now;
    const bool gone = !readInstalled(lua.info().id, now);
    if (gone || strcmp(now.version, lua.info().version)) {
      setView(View::Launcher);
      sel = 0;
    }
  }
  refreshInstalled();
  const int count = currentListCount();
  if (count > 0 && sel >= count && view == View::Launcher) sel = count - 1;
  if (view == View::Launcher || view == View::Store) redraw();
}

void handleIncoming() {
  static Line line;
  while (relayTakeDeferred(line) || bleTakeLine(line)) {
    lastActivityMs = millis();  // a transfer or a live app keeps the X4 awake
    Result r;
    handleLine(line, r);
    if (r.hasMsg) {
      const bool open = appOpen && lua.running() && !strcmp(r.msgId, lua.info().id) &&
                        (lua.info().permissions & PermPhone);
      r.reply = open ? "{\"ok\":true}\n" : "{\"ok\":false,\"error\":\"app is not open\"}\n";
    }
    if (!r.reply.empty()) sendLine(r.reply.c_str());
    if (r.hasMsg && appOpen && !strcmp(r.msgId, lua.info().id) && (lua.info().permissions & PermPhone)) {
      lua.message(r.msg);
      afterLua();
    }
    if (r.wantHello) {
      // The phone's ping says it can fetch for us; an update that failed can run now.
      if (relayAvailable() && !dashProblem.empty()) dashPending = true;
      sendHello();
      sendHighlight();
      // The phone asks once it is listening, so it cannot have missed this.
      if (appOpen) sendAppEvent("app_open", lua.info());
    }
    if (r.changed) afterModelChange(r.changedId);
    if (r.hasOpen) openAppById(r.openId);
    if (r.appsChanged) appsChanged(r.appsId);
    if (r.hasRun) openInstalled(r.runId);
    if (r.wantOta) openUpdate();
    if (r.netChanged && (view == View::Settings || view == View::SysStatus)) redraw();
    if (r.dashChanged) {
      const DashSettings before = dset;
      dset = dashLoadSettings();
      if (dset.town != before.town || dset.lat != before.lat || dset.lon != before.lon) {
        weather = Weather{};
        dashProblem.clear();
        dashPending = dset.hasTown();
        if (view == View::Home || view == View::DashSettings) redraw();
      }
    }
    if (r.netTest) testWifi();
    if (r.hlAck) {
      if (r.hlOk) {
        outboxRemove(r.hlAck);
        sendHighlight();  // the next one
      }
      if (view == View::BookMenu) redraw();
    }
    if (r.filesChanged) {
      refreshBooks();
      if (view == View::Book) {  // the open book may have been replaced
        reopenBook();
        redraw();
      }
      if (view == View::Books && sel >= bookCount) sel = 0;
      if (view == View::Home || view == View::Launcher || view == View::Books || view == View::SysStatus) redraw();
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
    SdMan.ensureDirectoryExists("/apps");
    refreshInstalled();
  }
  refreshBattery();
  {
    Preferences p;
    if (p.begin("x4", true)) {
      timeoutMinutes = p.getInt("timeout", timeoutMinutes);
      p.end();
    }
  }
  {
    Preferences p;
    if (p.begin("x4", true)) {
      readerStyle.size = p.getInt("rsize", readerStyle.size);
      readerStyle.spacing = p.getInt("rspace", readerStyle.spacing);
      readerStyle.margins = p.getInt("rmargin", readerStyle.margins);
      readerStyle.justify = p.getInt("rjust", 1) != 0;
      p.end();
    }
  }
  {
    Preferences p;
    if (p.begin("x4", true)) {
      copyStr(lastBook, p.getString("lastbook", "").c_str(), kBookLen);
      p.end();
    }
  }
  epub.setBusy([] { showBusy("Books", "Preparing the next chapter..."); });
  if (sdOk) SdMan.remove("/brief/today");  // the morning brief was removed in 0.5.1
  loadDashCache();                  // the last weather at once
  dashPending = false;              // fetched by Update now, or when it is three hours old
  lastActivityMs = millis();

  static freeink::ui::DisplayTarget target(display.getFrameBuffer(), display.getDisplayWidth(),
                                           display.getDisplayHeight(), display.getDisplayWidthBytes());
  target.setFont(FontSmall, kSmallFont);
  target.setFont(FontBody, kBodyFont);
  target.setFont(FontTitle, kTitleFont);
  target.setFont(FontReader, kReaderFont);
  target.setFont(FontHuge, kHugeFont);
  static UiApp appInstance(target, target.deviceContext());
  app = &appInstance;
  app->setClearColor(freeink::ui::Color::White);
  app->setScreen(screenFn, nullptr);
  app->on(ActionSelect, onSelect, nullptr);

  if (!bleStart("X4 Companion")) Serial.println("BLE start failed");

  inputQueue = xQueueCreate(16, sizeof(InputEvent));
  relayCancelled = homePressedWhileBusy;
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

  if ((view == View::Home || view == View::Launcher || view == View::SysStatus) && millis() - lastBatteryMs > 30000) {
    const int before = batteryPct;
    refreshBattery();
    if (batteryPct != before) redraw();
  }

  if (appOpen) {
    lua.poll(millis());
    afterLua();
  }
  if (!markedValid && millis() > 20000) markRunningFirmwareGood();

  InputEvent ev;
  while (xQueueReceive(inputQueue, &ev, 0) == pdTRUE) handleInput(ev);

  // Give the reader's memory back once the book is left (the power menu returns to it).
  const bool inBook = view == View::Book || view == View::BookMenu || view == View::BookList ||
                      view == View::BookStyle || view == View::PowerMenu;
  if (epub.isOpen() && !inBook) epub.close();
  drawIfDirty();
  if (view == View::Home && !busyTitle && dashConfigured()) {
    if (millis() - dashTriedAt > kDashEveryMs && dashTriedAt) dashPending = true;
    if (dashPending && (relayAvailable() || millis() > kPhoneWaitMs) && millis() - lastInputMs > kQuietMs) {
      dashPending = false;
      refreshDashboard(/*manual=*/false);
    }
  }
  if (timeoutMinutes && millis() - lastActivityMs > static_cast<uint32_t>(timeoutMinutes) * 60000u) idleSleep();
  delay(10);
}
