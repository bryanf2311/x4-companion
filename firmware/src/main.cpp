// X4 Companion OS v0.2 for the Xteink X4 Pro.
//   Launcher: Books, Status, plus apps pushed from the phone.
//   Apps: list (tap a row to send an event to the phone), text, status.
//   Books: .txt / .md files in /books on the SD card. Works without a phone.
//
// Controls:
//   Left / Right button : move selection, or previous / next page
//   Tap a row           : open it (lists) / next page (right half of a page)
//   Tap left half       : previous page (reader)
//   Home pad            : back (one level)
//   Swipe right         : back (one level)
//   Tap "<" in header   : back (one level)
//   Power click         : sleep (wake with the power button)
//   Power hold          : menu with Restart / Power off / Cancel
//                         (click picks the highlighted item; Left/Right/tap to choose)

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
#include <freertos/task.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "ble_link.h"
#include "model.h"
#include "pager.h"
#include "protocol.h"

SET_LOOP_TASK_STACK_SIZE(24 * 1024);

using namespace companion;
using App = freeink::ui::FreeInkApp<32, 16>;
using freeink::ui::ActionId;
using freeink::ui::ListItem;
using freeink::ui::TextStyle;

namespace {

#ifndef COMPANION_VERSION
#define COMPANION_VERSION "0.2.5"
#endif

enum : ActionId { ActionSelect = 1 };

enum class View : uint8_t { Launcher, Books, Book, AppList, AppText, AppStatus, SysStatus, PowerMenu, Light };

constexpr int kMaxBooks = 24;
constexpr int kBookLen = 48;
constexpr int kVisibleRows = 6;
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
bool needsRender = true;
bool sdOk = false;
int batteryPct = -1;
uint32_t lastBatteryMs = 0;
char bootReason[24] = "unknown";
char lastDisconnect[40] = "none yet";

// Power menu (hold the power button) and back navigation.
constexpr unsigned long kMenuHoldMs = 700;
constexpr int kPowerMenuCount = 3;  // Restart, Power off, Cancel
constexpr int kBackTapHeight = 64;  // logical px: taps above this with x in the left third go back
View menuReturnView = View::Launcher;
int menuReturnSel = 0;
bool swipeTracking = false;
float swipeStartX = 0, swipeStartY = 0, swipeLastX = 0, swipeLastY = 0;

// Frontlight (cool GPIO8 / warm GPIO9 via LEDC on the X4 Pro).
FrontlightManager frontlight;
uint8_t lightPct = 30;
uint32_t loopMaxMs = 0;  // slowest UI loop pass since boot, shown on Status

// ---------- hardware buttons ----------
// A task samples the three button GPIOs every 5 ms, so a press is recorded even when
// the UI loop is busy. Left = GPIO0 (BTN_UP), Right = GPIO7 (BTN_DOWN), Power = GPIO3.
// All three read LOW when pressed.
constexpr int kPinLeft = 0;
constexpr int kPinRight = 7;
constexpr int kPinPower = 3;
constexpr uint32_t kKeyDebounceMs = 20;

volatile bool leftPending = false;
volatile bool rightPending = false;
volatile uint32_t leftPresses = 0;
volatile uint32_t rightPresses = 0;
volatile uint32_t powerPresses = 0;
volatile bool powerDown = false;
volatile bool powerPressEdge = false;
volatile bool powerReleaseEdge = false;
volatile uint32_t powerPressAt = 0;
volatile uint32_t powerReleaseAt = 0;

bool takeLeft() {
  if (!leftPending) return false;
  leftPending = false;
  return true;
}

bool takeRight() {
  if (!rightPending) return false;
  rightPending = false;
  return true;
}

// Called from keyTask only.
void onKeyChange(int key, bool pressed, uint32_t now) {
  switch (key) {
    case 0:
      if (pressed) {
        leftPending = true;
        leftPresses = leftPresses + 1;
      }
      break;
    case 1:
      if (pressed) {
        rightPending = true;
        rightPresses = rightPresses + 1;
      }
      break;
    default:
      powerDown = pressed;
      if (pressed) {
        powerPressAt = now;
        powerPressEdge = true;
        powerPresses = powerPresses + 1;
      } else {
        powerReleaseAt = now;
        powerReleaseEdge = true;
      }
      break;
  }
}

void keyTask(void*) {
  const int pins[3] = {kPinLeft, kPinRight, kPinPower};
  bool stable[3] = {false, false, false};
  bool candidate[3] = {false, false, false};
  uint32_t since[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) pinMode(pins[i], INPUT_PULLUP);
  for (;;) {
    const uint32_t now = millis();
    for (int i = 0; i < 3; ++i) {
      const bool pressed = digitalRead(pins[i]) == LOW;
      if (pressed != candidate[i]) {
        candidate[i] = pressed;
        since[i] = now;
      } else if (pressed != stable[i] && now - since[i] >= kKeyDebounceMs) {
        stable[i] = pressed;
        onKeyChange(i, pressed, now);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void adjustLight(int delta) {
  int v = static_cast<int>(lightPct) + delta;
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  lightPct = static_cast<uint8_t>(v);
  frontlight.setBrightness(lightPct);
  needsRender = true;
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

const char* disconnectText(int reason, char* buf, size_t cap) {
  switch (reason) {
    case 0x08: return "link timeout";
    case 0x13: return "phone closed";
    case 0x16: return "phone left";
    case 0x3E: return "no connection";
    default:
      snprintf(buf, cap, "code 0x%02x", reason);
      return buf;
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

int topFor(int selected) {
  return selected >= kVisibleRows ? selected - kVisibleRows + 1 : 0;
}

void refreshBattery() {
  uint16_t pct = 0;
  batteryPct = battery.readPercentageChecked(pct) ? static_cast<int>(pct) : -1;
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

void pagerLoad() {
  if (!readPage(pager.src, pager.starts[pager.idx], pager.text, sizeof pager.text, pager.next)) {
    pager.text[0] = '\0';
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
    if (pager.known >= static_cast<int>(kMaxPages)) return;
    pager.starts[pager.known] = pager.next;
    pager.idx = pager.known;
    pager.known++;
  }
  pagerLoad();
  saveProgress();
}

void pagerPrev() {
  if (pager.idx == 0) return;
  pager.idx--;
  pagerLoad();
  saveProgress();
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
  copyStr(pager.title, bookFile, kTitleLen);
  size_t start = loadProgress(pager.progressPath);
  if (start >= pager.total) start = 0;
  pagerStart(start);
  view = View::Book;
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
  view = View::AppText;
}

bool openAppById(const char* id) {
  AppSlot* a = gApps.find(id);
  if (!a) return false;
  copyStr(appId, id, kIdLen);
  sel = 0;
  switch (a->kind) {
    case Kind::List: view = View::AppList; break;
    case Kind::Text: openTextApp(*a); break;
    case Kind::Status: view = View::AppStatus; break;
    default: return false;
  }
  return true;
}

int buildLauncher(Entry* out, int cap) {
  int n = 0;
  if (n < cap) {
    copyStr(out[n].id, "books", kIdLen);
    copyStr(out[n].title, "Books", kTitleLen);
    snprintf(out[n].sub, sizeof out[n].sub, "%d on SD card", bookCount);
    out[n].kind = Kind::None;
    n++;
  }
  if (n < cap) {
    copyStr(out[n].id, "status", kIdLen);
    copyStr(out[n].title, "Status", kTitleLen);
    snprintf(out[n].sub, sizeof out[n].sub, "battery %d%%", batteryPct);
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
      case Kind::List: snprintf(out[n].sub, sizeof out[n].sub, "list, %d rows", a->itemCount); break;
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
    case View::AppStatus: {
      AppSlot* a = gApps.find(appId);
      return a ? a->rowCount : 0;
    }
    case View::SysStatus: return 7;
    default: return 0;
  }
}

void openEntry(const Entry& e) {
  if (!strcmp(e.id, "books")) {
    refreshBooks();
    view = View::Books;
    sel = 0;
    return;
  }
  if (!strcmp(e.id, "status")) {
    refreshBattery();
    view = View::SysStatus;
    sel = 0;
    return;
  }
  if (!strcmp(e.id, "light")) {
    view = View::Light;
    sel = 0;
    return;
  }
  openAppById(e.id);
}

void goBack() {
  if (view == View::PowerMenu) {
    view = menuReturnView;
    sel = menuReturnSel;
    return;
  }
  switch (view) {
    case View::Book: saveProgress(); view = View::Books; break;
    case View::Books:
    case View::AppList:
    case View::AppText:
    case View::AppStatus:
    case View::SysStatus:
    case View::Light: view = View::Launcher; break;
    default: break;
  }
  sel = 0;
}

// Keeps the open view valid after the app store changed.
void afterModelChange(const char* changedId) {
  bool appView = view == View::AppList || view == View::AppText || view == View::AppStatus;
  if (appView && !gApps.find(appId)) {
    view = View::Launcher;
    sel = 0;
  } else if (view == View::AppText && changedId && !strcmp(changedId, appId)) {
    if (AppSlot* a = gApps.find(appId)) openTextApp(*a);
  }
  int count = currentListCount();
  if (sel >= count) sel = count > 0 ? count - 1 : 0;
}

// ---------- rendering ----------

void drawMessage(App::ScreenType& screen, const char* text) {
  TextStyle style;
  style.maxLines = 6;
  freeink::ui::drawText(screen.target(), screen.body(), text, style);
}

// Titles on sub-screens start with "< " so the tap-to-go-back area is visible.
void headerTitle(App::ScreenType& screen, const char* title, const char* sub) {
  char buf[64];
  snprintf(buf, sizeof buf, "< %s", title);
  screen.header(buf, sub);
}

void renderLauncher(App::ScreenType& screen) {
  char sub[48];
  snprintf(sub, sizeof sub, "%s  |  %d%%", bleConnected() ? "phone linked" : "no phone",
           batteryPct);
  screen.header("X4 Companion", sub);

  Entry entries[kMaxEntries];
  int n = buildLauncher(entries, kMaxEntries);
  ListItem items[kMaxEntries];
  for (int i = 0; i < n; ++i) {
    items[i].label = entries[i].title;
    items[i].subtitle = entries[i].sub;
    items[i].actionValue = static_cast<int16_t>(i);
  }
  screen.list(items, n, sel, ActionSelect, topFor(sel));
}

void renderBooks(App::ScreenType& screen) {
  char sub[40];
  snprintf(sub, sizeof sub, "%d files in /books", bookCount);
  headerTitle(screen, "Books", sub);
  if (bookCount == 0) {
    drawMessage(screen,
                "No books yet.\nCopy .txt or .md files into /books on the SD card, or send one from the phone app.");
    return;
  }
  ListItem items[kMaxBooks];
  for (int i = 0; i < bookCount; ++i) {
    items[i].label = bookNames[i];
    items[i].actionValue = static_cast<int16_t>(i);
  }
  screen.list(items, bookCount, sel, ActionSelect, topFor(sel));
}

void renderPager(App::ScreenType& screen) {
  char sub[32];
  int pct = pager.total > 0 ? static_cast<int>(pager.starts[pager.idx] * 100 / pager.total) : 0;
  snprintf(sub, sizeof sub, "%d%%  |  page %d", pct, pager.idx + 1);
  headerTitle(screen, pager.title, sub);
  TextStyle style;
  style.maxLines = 40;
  freeink::ui::drawText(screen.target(), screen.body(), pager.text, style);
}

void renderAppList(App::ScreenType& screen) {
  AppSlot* a = gApps.find(appId);
  if (!a) return drawMessage(screen, "This app was removed.");
  headerTitle(screen, a->title, a->id);
  if (a->itemCount == 0) return drawMessage(screen, "Nothing here yet.");
  ListItem items[kMaxItems];
  for (int i = 0; i < a->itemCount; ++i) {
    items[i].label = a->items[i].label;
    items[i].subtitle = a->items[i].sub;
    items[i].actionValue = static_cast<int16_t>(i);
  }
  screen.list(items, a->itemCount, sel, ActionSelect, topFor(sel));
}

void renderRows(App::ScreenType& screen, const char* title, const char* subtitle, const Row* rows, int count) {
  headerTitle(screen, title, subtitle);
  if (count == 0) return drawMessage(screen, "Nothing here yet.");
  ListItem items[kMaxRows];
  for (int i = 0; i < count; ++i) {
    items[i].label = rows[i].key;
    items[i].value = rows[i].value;
    items[i].actionValue = static_cast<int16_t>(i);
  }
  screen.list(items, count, sel, ActionSelect, topFor(sel));
}

void renderAppStatus(App::ScreenType& screen) {
  AppSlot* a = gApps.find(appId);
  if (!a) return drawMessage(screen, "This app was removed.");
  renderRows(screen, a->title, a->id, a->rows, a->rowCount);
}

void renderSysStatus(App::ScreenType& screen) {
  Row rows[11];
  copyStr(rows[0].key, "Firmware", kKeyLen);
  copyStr(rows[0].value, COMPANION_VERSION, kValLen);
  copyStr(rows[1].key, "Boot reset", kKeyLen);
  copyStr(rows[1].value, bootReason, kValLen);
  copyStr(rows[2].key, "Battery", kKeyLen);
  if (batteryPct >= 0) snprintf(rows[2].value, kValLen, "%d%%", batteryPct);
  else copyStr(rows[2].value, "unknown", kValLen);
  copyStr(rows[3].key, "Phone", kKeyLen);
  copyStr(rows[3].value, bleConnected() ? "connected" : "not connected", kValLen);
  copyStr(rows[4].key, "Last disconnect", kKeyLen);
  copyStr(rows[4].value, lastDisconnect, kValLen);
  copyStr(rows[5].key, "SD card", kKeyLen);
  copyStr(rows[5].value, sdOk ? "ready" : "not found", kValLen);
  copyStr(rows[6].key, "Books", kKeyLen);
  snprintf(rows[6].value, kValLen, "%d", bookCount);
  copyStr(rows[7].key, "Light", kKeyLen);
  snprintf(rows[7].value, kValLen, "%d%%", lightPct);
  copyStr(rows[8].key, "Buttons now", kKeyLen);
  snprintf(rows[8].value, kValLen, "L%d R%d P%d", digitalRead(kPinLeft), digitalRead(kPinRight),
           digitalRead(kPinPower));
  copyStr(rows[9].key, "Presses L/R/P", kKeyLen);
  snprintf(rows[9].value, kValLen, "%lu/%lu/%lu", static_cast<unsigned long>(leftPresses),
           static_cast<unsigned long>(rightPresses), static_cast<unsigned long>(powerPresses));
  copyStr(rows[10].key, "Loop max ms", kKeyLen);
  snprintf(rows[10].value, kValLen, "%lu", static_cast<unsigned long>(loopMaxMs));
  renderRows(screen, "Status", "device", rows, 11);
}

void renderPowerMenu(App::ScreenType& screen) {
  headerTitle(screen, "Power", "pick an action");
  static const char* const kLabels[kPowerMenuCount] = {"Restart", "Power off", "Cancel"};
  static const char* const kSubs[kPowerMenuCount] = {
      "reboot the X4", "on battery turns off; on USB it sleeps", "close this menu"};
  ListItem items[kPowerMenuCount];
  for (int i = 0; i < kPowerMenuCount; ++i) {
    items[i].label = kLabels[i];
    items[i].subtitle = kSubs[i];
    items[i].actionValue = static_cast<int16_t>(i);
  }
  screen.list(items, kPowerMenuCount, sel, ActionSelect, 0);
}

void renderLight(App::ScreenType& screen) {
  char sub[32];
  snprintf(sub, sizeof sub, "brightness %d%%", lightPct);
  headerTitle(screen, "Light", sub);
  drawMessage(screen, "Left button: dimmer\nRight button: brighter\nTap < to go back");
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
  }
}

// ---------- input ----------

void activatePowerMenuItem(int i);

void onSelect(const freeink::ui::ActionEvent& ev, void*) {
  int i = ev.value;
  if (i < 0) return;
  sel = i;
  switch (view) {
    case View::PowerMenu: activatePowerMenuItem(i); break;
    case View::Launcher: {
      Entry entries[kMaxEntries];
      int n = buildLauncher(entries, kMaxEntries);
      if (i < n) openEntry(entries[i]);
      break;
    }
    case View::Books: openBook(i); break;
    case View::AppList: {
      AppSlot* a = gApps.find(appId);
      if (a && i < a->itemCount) sendEvent(appId, a->items[i].id);
      break;
    }
    default: break;
  }
  needsRender = true;
}

void moveSel(int delta) {
  int count = currentListCount();
  if (count == 0) return;
  int next = sel + delta;
  if (next < 0) next = 0;
  if (next >= count) next = count - 1;
  if (next != sel) {
    sel = next;
    needsRender = true;
  }
}

void handleButtons() {
  const bool up = takeLeft();     // physical Left (GPIO0)
  const bool down = takeRight();  // physical Right (GPIO7)
  // Home pad: the GT911 home key, reported on press.
  const bool back = buttons.wasHomeKeyPressed();
  if (!up && !down && !back) return;

  if (view == View::Light) {
    if (up) adjustLight(-10);
    if (down) adjustLight(10);
    if (back) goBack();
    needsRender = true;
    return;
  }

  if (view == View::Book || view == View::AppText) {
    if (up) pagerPrev();
    else if (down) pagerNext();
    else if (back) goBack();
    needsRender = true;
    return;
  }
  if (back) {
    goBack();
    needsRender = true;
    return;
  }
  if (up) moveSel(-1);
  if (down) moveSel(1);
}

// ---------- swipe back ----------

// A horizontal swipe to the right goes back one level. Positions are normalized
// in the panel's native frame, so map both ends to logical coordinates first.
// Tracks the finger from press to release. The SDK's own swipe event does not
// fire on this unit, so this uses the same touch reads the taps use.
void handleSwipe() {
  float nx = 0, ny = 0;
  if (buttons.wasTouchPressedAt(nx, ny)) {
    swipeTracking = true;
    swipeStartX = swipeLastX = nx;
    swipeStartY = swipeLastY = ny;
  }
  if (!swipeTracking) return;
  if (buttons.isTouchHeldAt(nx, ny)) {
    swipeLastX = nx;
    swipeLastY = ny;
  }
  if (!buttons.wasTouchReleased()) return;
  swipeTracking = false;
  const freeink::ui::Point a = freeink::ui::touchToLogical(app->device(), swipeStartX, swipeStartY);
  const freeink::ui::Point b = freeink::ui::touchToLogical(app->device(), swipeLastX, swipeLastY);
  const int dx = static_cast<int>(b.x) - static_cast<int>(a.x);
  const int dy = static_cast<int>(b.y) - static_cast<int>(a.y);
  if (dx > static_cast<int>(app->device().width) / 4 && abs(dx) > 2 * abs(dy)) {
    goBack();
    needsRender = true;
  }
}

// ---------- power ----------

bool powerMenuOpened = false;  // this press already opened the menu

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
  BoardConfig::driveReleasingHold(BoardConfig::ACTIVE.power.latch0, LOW);
  delay(500);
  enterSleep(/*keepLatch=*/false);
}

void openPowerMenu() {
  if (view == View::PowerMenu) return;
  menuReturnView = view;
  menuReturnSel = sel;
  view = View::PowerMenu;
  sel = 0;
  needsRender = true;
}

// Restart, Power off, or Cancel (Cancel returns to the previous screen).
void activatePowerMenuItem(int i) {
  switch (i) {
    case 0: esp_restart(); break;  // setup() re-asserts the power latch
    case 1: powerOff(); break;     // does not return
    default:
      goBack();
      needsRender = true;
      break;
  }
}

// Hold the power button past kMenuHoldMs to open the menu. A click while the menu
// is open picks the highlighted item. A click elsewhere sleeps the device.
void handlePower() {
  if (powerPressEdge) {
    powerPressEdge = false;
    powerMenuOpened = false;
  }
  // Open the menu while the button is still held past kMenuHoldMs.
  if (powerDown && !powerMenuOpened && millis() - powerPressAt >= kMenuHoldMs) {
    powerMenuOpened = true;
    openPowerMenu();
  }
  if (!powerReleaseEdge) return;
  powerReleaseEdge = false;
  if (powerMenuOpened) return;  // the hold that opened the menu; releasing it does nothing
  // A hold that ended before the loop caught it still opens the menu.
  if (powerReleaseAt - powerPressAt >= kMenuHoldMs) {
    openPowerMenu();
    return;
  }
  if (view == View::PowerMenu) {  // a click picks the highlighted item
    activatePowerMenuItem(sel);
    return;
  }
  enterSleep(/*keepLatch=*/true);
}

// ---------- BLE commands ----------

void handleIncoming() {
  Line line;
  while (bleTakeLine(line)) {
    Result r;
    handleLine(line, r);
    if (r.reply[0]) sendLine(r.reply);
    if (r.wantHello) sendHello();
    if (r.changed) afterModelChange(r.changedId);
    if (r.hasOpen) openAppById(r.openId);
    needsRender = true;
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
  xTaskCreatePinnedToCore(keyTask, "keys", 4096, nullptr, 2, nullptr, 0);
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
  static App appInstance(target, target.deviceContext());
  app = &appInstance;
  app->setClearColor(freeink::ui::Color::White);
  app->setScreen(screenFn, nullptr);
  app->on(ActionSelect, onSelect, nullptr);

  if (!bleStart("X4 Companion")) Serial.println("BLE start failed");
  Serial.println("ready");
}

void loop() {
  const uint32_t loopStart = millis();
  buttons.update();
  handlePower();

  if (bleTakeConnect()) {
    sendHello();
    needsRender = true;
  }
  int reason = 0;
  if (bleTakeDisconnect(reason)) {
    disconnectText(reason, lastDisconnect, sizeof lastDisconnect);
    fileTransferReset();
    needsRender = true;
  }

  handleIncoming();

  if (view == View::SysStatus && millis() - lastBatteryMs > 30000) {
    refreshBattery();
    needsRender = true;
  }

  handleButtons();
  handleSwipe();

  freeink::ui::InputSnapshot snap;
  float nx = 0, ny = 0;
  if (buttons.wasTouchTap(nx, ny)) {
    freeink::ui::Point p = freeink::ui::touchToLogical(app->device(), nx, ny);
    if (view != View::Launcher && p.y < kBackTapHeight && p.x < static_cast<int>(app->device().width) / 3) {
      goBack();  // tap the header's left side to go back
    } else if (view == View::Book || view == View::AppText) {
      if (p.x < app->device().width / 2) pagerPrev();
      else pagerNext();
    } else {
      snap.touchReleased = true;
      snap.touchX = p.x;
      snap.touchY = p.y;
    }
    needsRender = true;
  }

  if (needsRender) {
    needsRender = false;
    app->render(snap);
    freeink::ui::present(display, app->lastRenderRefreshHint());
  }

  delay(10);
}
