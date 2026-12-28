// Runs one .xte bundle through the firmware's real installer and Lua host, and
// saves what the X4 would show. Used by tools/preview.py.
//   preview <work dir> <step>...
// Steps: shot | left | right | back | tap:X,Y | hold:X,Y | msg:JSON | connected | disconnected | wait:MS
#include <Arduino.h>
#include <FreeInkUIDisplayTarget.h>
#include <SDCardManager.h>

#include <cstdio>
#include <cstring>

#include "bundle.h"
#include "draw.h"
#include "fonts.h"
#include "luaapp.h"

std::atomic<int> gPins[64];
SerialStub Serial;
SdStub SdMan;
std::string gSdRoot;

using namespace companion;

struct Host : LuaHost {
  bool connected = true;
  bool phoneConnected() override { return connected; }
  void phoneSend(const char*, const std::string& json) override { printf("app -> phone: %s\n", json.c_str()); }
  bool httpGet(const std::string& url, int& status, std::string& body, std::string&) override {
    printf("app fetches %s (the preview answers 200 with a placeholder)\n", url.c_str());
    status = 200;
    body = "preview";
    return true;
  }
};

int main(int argc, char** argv) {
  const std::string work = argv[1];
  gSdRoot = work + "/sd";
  static uint8_t fb[48000];
  freeink::ui::DisplayTarget target(fb, 800, 480, 100);
  target.setFont(FontSmall, kSmallFont);
  target.setFont(FontBody, kBodyFont);
  target.setFont(FontTitle, kTitleFont);
  target.setFont(FontReader, kReaderFont);
  target.setFont(FontHuge, kHugeFont);

  char err[96] = {};
  if (!installBundle(kIncomingBundle, err, sizeof err)) {
    printf("ERROR: the X4 would refuse this bundle: %s\n", err);
    return 1;
  }
  AppInfo info[kMaxInstalled];
  if (listInstalled(info, kMaxInstalled) != 1) return printf("ERROR: app did not install\n"), 1;

  Host host;
  LuaApp app;
  app.start(info[0], host);
  int shots = 0;
  const auto draw = [&] {
    memset(fb, 0xFF, sizeof fb);
    if (app.error().empty()) app.draw(target);
  };
  const auto failed = [&](const char* after) {
    if (app.error().empty()) return false;
    printf("ERROR after %s: %s\n", after, app.error().c_str());
    return true;
  };
  draw();
  if (failed("opening")) return 1;
  for (int i = 2; i < argc; ++i) {
    const std::string step = argv[i];
    int x = 0, y = 0;
    if (step == "shot") {
      draw();
      FILE* f = fopen((work + "/shot" + std::to_string(++shots) + ".pbm").c_str(), "wb");
      fprintf(f, "P1\n480 800\n");
      for (int py = 0; py < 800; ++py) {
        for (int px = 0; px < 480; ++px) {
          const int panelX = py, panelY = 479 - px;
          fputs((fb[panelY * 100 + panelX / 8] >> (7 - panelX % 8)) & 1 ? "0 " : "1 ", f);
        }
      }
      fclose(f);
    } else if (step == "left" || step == "right") {
      app.button(step.c_str());
    } else if (step == "back") {
      if (!app.back()) printf("back: the app would close\n");
    } else if (sscanf(step.c_str(), "tap:%d,%d", &x, &y) == 2) {
      app.tap(x, y);
    } else if (sscanf(step.c_str(), "hold:%d,%d", &x, &y) == 2) {
      app.hold(x, y);
    } else if (step.rfind("msg:", 0) == 0) {
      app.message(step.substr(4));
    } else if (step == "connected" || step == "disconnected") {
      host.connected = step == "connected";
      app.phone(host.connected);
    } else if (step.rfind("wait:", 0) == 0) {
      app.poll(millis() + static_cast<uint32_t>(atoi(step.c_str() + 5)));
    } else {
      return printf("ERROR: unknown step %s\n", step.c_str()), 1;
    }
    draw();
    if (failed(step.c_str())) return 1;
    if (app.wantsExit()) {
      printf("the app asked to close after %s\n", step.c_str());
      break;
    }
  }
  app.stop();
  printf("ok: %s %s runs\n", info[0].id, info[0].version);
  return 0;
}
