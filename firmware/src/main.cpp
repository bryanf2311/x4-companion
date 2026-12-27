// X4 Companion: shows messages pushed from a phone over BLE on the X4 Pro's
// e-ink panel. One card per app; newest first.
//
// Controls:
//   Left / Right button  : move selection (list) / go back (detail)
//   Tap a row            : open message
//   Tap anywhere (detail): back to list

#include <Arduino.h>
#include <ArduinoJson.h>
#include <EInkDisplay.h>
#include <FreeInkApp.h>
#include <FreeInkUIDisplayTarget.h>
#include <InputManager.h>
#include <XteinkDetect.h>

#include "ble_link.h"
#include "store.h"

SET_LOOP_TASK_STACK_SIZE(24 * 1024);

using namespace companion;
using App = freeink::ui::FreeInkApp<32, 16>;
using freeink::ui::ActionId;

namespace {

enum : ActionId { ActionOpen = 1, ActionBack = 2 };

enum class View : uint8_t { List, Detail };

struct UiState {
  View view = View::List;
  int16_t selected = 0;
  char openApp[kAppLen] = {};
};

// Pins from the X4 Pro board profile (SCLK 12, MOSI 11, CS 13, DC 18, RST 14, BUSY 6).
EInkDisplay display(12, 11, 13, 18, 14, 6);
InputManager buttons;
Store store;
UiState ui;
App* app = nullptr;
bool needsRender = true;

void drawEmpty(App::ScreenType& screen) {
  freeink::ui::TextStyle style;
  style.maxLines = 3;
  freeink::ui::drawText(screen.target(), screen.body(),
                        "No messages yet.\nSend one from the iPhone app.", style);
}

void listScreen(App::ScreenType& screen, void* user) {
  auto& s = *static_cast<UiState*>(user);
  screen.header("X4 Companion", bleConnected() ? "Phone connected" : "Waiting for phone");

  const int n = store.count();
  if (n == 0) {
    drawEmpty(screen);
    return;
  }

  freeink::ui::ListItem items[kMaxApps];
  for (int i = 0; i < n; ++i) {
    items[i].label = store.at(i).title;
    items[i].subtitle = store.at(i).app;
    items[i].actionValue = i;
  }
  if (s.selected >= n) s.selected = n - 1;
  screen.list(items, n, s.selected, ActionOpen);
}

void detailScreen(App::ScreenType& screen, void* user) {
  auto& s = *static_cast<UiState*>(user);
  int idx = store.indexOf(s.openApp);
  if (idx < 0) {  // message was evicted while open
    s.view = View::List;
    listScreen(screen, user);
    return;
  }
  const Message& m = store.at(idx);
  screen.header(m.title, m.app);

  const freeink::ui::FooterAction footer[] = {{.label = "Back", .action = ActionBack}};
  screen.footer(footer, 1);

  freeink::ui::TextStyle style;
  style.maxLines = 24;
  freeink::ui::drawText(screen.target(), screen.body(), m.body, style);
}

void currentScreen(App::ScreenType& screen, void* user) {
  auto& s = *static_cast<UiState*>(user);
  if (s.view == View::Detail) {
    detailScreen(screen, user);
  } else {
    listScreen(screen, user);
  }
}

void handleOpen(const freeink::ui::ActionEvent& event, void* user) {
  auto& s = *static_cast<UiState*>(user);
  if (event.value < 0 || event.value >= store.count()) return;
  s.selected = event.value;
  strncpy(s.openApp, store.at(event.value).app, kAppLen - 1);
  s.openApp[kAppLen - 1] = '\0';
  s.view = View::Detail;
  needsRender = true;
}

void handleBack(const freeink::ui::ActionEvent&, void* user) {
  static_cast<UiState*>(user)->view = View::List;
  needsRender = true;
}

// Parses one JSON line from the phone and stores it. Returns an ack string.
const char* handleLine(const Line& line) {
  if (line.bad) return "{\"ok\":false,\"error\":\"line too long\"}\n";
  if (line.len == 0) return nullptr;  // blank line, ignore silently

  JsonDocument doc;
  if (deserializeJson(doc, line.text, line.len)) {
    return "{\"ok\":false,\"error\":\"invalid json\"}\n";
  }
  const char* app = doc["app"];
  const char* title = doc["title"];
  const char* body = doc["body"] | "";
  if (!app || !*app || !title || !*title) {
    return "{\"ok\":false,\"error\":\"need app and title\"}\n";
  }
  store.upsert(app, title, body);
  ui.selected = 0;  // show the newest card
  needsRender = true;
  return "{\"ok\":true}\n";
}

}  // namespace

void setup() {
  Serial.begin(115200);
  freeink::applyXteinkDisplayController();  // SSD1677 / UC8179 / UC8279 detected at boot
  display.begin();
  buttons.begin();

  static freeink::ui::DisplayTarget target(display.getFrameBuffer(), display.getDisplayWidth(),
                                           display.getDisplayHeight(),
                                           display.getDisplayWidthBytes());
  static App appInstance(target, target.deviceContext());
  app = &appInstance;
  app->setClearColor(freeink::ui::Color::White);
  app->setScreen(currentScreen, &ui);
  app->on(ActionOpen, handleOpen, &ui);
  app->on(ActionBack, handleBack, &ui);

  if (!bleStart("X4 Companion")) {
    Serial.println("BLE start failed");
  }
  Serial.println("X4 Companion ready");
}

void loop() {
  buttons.update();

  // 1) Messages from the phone.
  Line line;
  while (bleTakeLine(line)) {
    const char* ack = handleLine(line);
    if (ack) bleSend(ack);
  }

  // 2) Buttons.
  if (ui.view == View::List) {
    const int n = store.count();
    if (buttons.wasPressed(InputManager::BTN_UP) && ui.selected > 0) {
      --ui.selected;
      needsRender = true;
    }
    if (buttons.wasPressed(InputManager::BTN_DOWN) && ui.selected < n - 1) {
      ++ui.selected;
      needsRender = true;
    }
  } else {
    if (buttons.wasPressed(InputManager::BTN_UP) || buttons.wasPressed(InputManager::BTN_DOWN) ||
        buttons.wasPressed(InputManager::BTN_BACK)) {
      ui.view = View::List;
      needsRender = true;
    }
  }

  // 3) Touch: a tap in detail view returns to the list; taps on list rows are
  //    routed through the app's interactions by render().
  freeink::ui::InputSnapshot snap;
  float nx = 0, ny = 0;
  if (buttons.wasTouchTap(nx, ny)) {
    if (ui.view == View::Detail) {
      ui.view = View::List;
      needsRender = true;
    } else {
      freeink::ui::Point p = freeink::ui::touchToLogical(app->device(), nx, ny);
      snap.touchReleased = true;
      snap.touchX = p.x;
      snap.touchY = p.y;
      needsRender = true;
    }
  }

  // 4) Redraw only when something changed (e-ink refreshes are slow and ghost).
  if (needsRender) {
    needsRender = false;
    app->render(snap);
    freeink::ui::present(display, app->lastRenderRefreshHint());
  }

  delay(10);
}
