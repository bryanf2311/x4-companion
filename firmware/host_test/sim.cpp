// Runs the real firmware UI (src/main.cpp) against simulated hardware and checks
// what reaches the panel. Usage: sim <empty work dir>. Screens are saved as .pbm.
#include "../src/main.cpp"

std::atomic<int> gPins[64];
SerialStub Serial;
Touch gTouch;
SdStub SdMan;
std::string gSdRoot;
int gLight = -1;

// ---- BLE link stub ----
std::mutex bleM;
std::deque<std::string> toDevice, fromDevice;
bool linkUp = false, connectFlag = false, dropFlag = false;
namespace companion {
bool bleStart(const char*) { return true; }
bool bleTakeLine(Line& l) {
  std::lock_guard<std::mutex> g(bleM);
  if (toDevice.empty()) return false;
  l.bad = false;
  l.len = toDevice.front().size();
  strcpy(l.text, toDevice.front().c_str());
  toDevice.pop_front();
  return true;
}
void bleSend(const char* t) { std::lock_guard<std::mutex> g(bleM); fromDevice.push_back(t); }
bool bleConnected() { return linkUp; }
bool bleTakeConnect() { bool c = connectFlag; connectFlag = false; return c; }
bool bleTakeDisconnect(int& r) { bool c = dropFlag; dropFlag = false; r = 0x213; return c; }
}  // namespace companion

int failures = 0;
std::string outDir;

// Runs loop() for `ms`, and until any redraw has finished.
void run(int ms) {
  const uint32_t end = millis() + ms;
  while (static_cast<int32_t>(millis() - end) < 0) loop();
}
void check(bool ok, const char* what) {
  printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}
void shot(const char* name) {
  FILE* f = fopen((outDir + "/" + name + ".pbm").c_str(), "wb");
  fprintf(f, "P1\n480 800\n");
  for (int y = 0; y < 800; ++y)
    for (int x = 0; x < 480; ++x) {
      const int px = y, py = 479 - x;
      fputs((display.glass[py * 100 + px / 8] >> (7 - px % 8)) & 1 ? "0 " : "1 ", f);
    }
  fclose(f);
}
// Runs `act`, then checks the expected screen is the one on the glass.
template <typename F>
void step(const char* what, View want, F&& act, bool wantRefresh = true) {
  const int before = display.refreshes;
  uint8_t old[48000];
  memcpy(old, display.glass, sizeof old);
  act();
  run(120);
  const bool refreshed = display.refreshes > before && memcmp(old, display.glass, sizeof old) != 0;
  const bool current = memcmp(display.fb, display.glass, sizeof display.fb) == 0;
  char msg[160];
  snprintf(msg, sizeof msg, "%s (view %d, refreshed %d)", what, static_cast<int>(view), refreshed);
  check(view == want && refreshed == wantRefresh && current && !dirty, msg);
}
void press(int pin, int ms = 60) { gPins[pin] = LOW; run(ms); gPins[pin] = HIGH; run(40); }
void home() { gTouch.home = true; run(60); gTouch.home = false; run(40); }
void place(int x, int y) { gTouch.x = y / 799.0f; gTouch.y = 1 - x / 479.0f; }  // logical -> panel
void tap(int x, int y) { place(x, y); gTouch.down = true; run(50); gTouch.down = false; run(40); }
void swipe(int x0, int x1, int y) {
  place(x0, y); gTouch.down = true; run(30);
  for (int i = 1; i <= 5; ++i) { place(x0 + (x1 - x0) * i / 5, y); run(20); }
  gTouch.down = false; run(40);
}
void phone(const std::string& s) { std::lock_guard<std::mutex> g(bleM); toDevice.push_back(s); }
int rowY(int i, int top) { return top + i * (kRowHeight + kRowGap) + 30; }
constexpr int kL = 108, kS = kHeaderHeight + 16;
template <typename F> std::string exitOf(F&& f) { try { f(); } catch (const Exit& e) { return e.why; } return "none"; }

int main(int, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  outDir = argv[1];
  gSdRoot = outDir + "/sd";
  std::filesystem::create_directories(gSdRoot + "/books");
  std::string book;
  for (int i = 0; i < 900; ++i) {
    book += "w" + std::to_string(i) + (i % 7 == 3 ? " \xE2\x80\x9Cquoted\xE2\x80\x9D caf\xC3\xA9 reading along the river" : " and then the light went");
    book += i % 40 == 39 ? ".\r\n\r\n" : " ";
  }
  const auto write = [](const std::string& n, const std::string& t) { FILE* f = fopen((gSdRoot + "/books/" + n).c_str(), "wb"); fwrite(t.data(), 1, t.size(), f); fclose(f); };
  write("A_Walk_by_the_River.txt", book);
  for (int i = 0; i < 11; ++i) write("Book_" + std::to_string(10 + i) + ".md", "Hello " + std::to_string(i));
  for (auto& p : gPins) p = HIGH;

  setup();
  run(100);
  check(display.fulls == 1, "first paint is a full refresh");
  shot("01-launcher");

  step("Right moves the selection", View::Launcher, [] { press(7); });
  step("Left moves it back", View::Launcher, [] { press(0); });
  step("Home on the launcher does nothing", View::Launcher, [] { home(); }, false);
  step("tap opens Books", View::Books, [] { tap(200, rowY(0, kL)); });
  shot("02-books");
  for (int i = 0; i < 9; ++i) press(7);
  run(100);
  check(sel == 9 && listTop > 0, "list scrolls with the selection");
  shot("03-books-scrolled");
  step("swipe right goes back", View::Launcher, [] { swipe(80, 380, 400); });
  step("tap opens Books again", View::Books, [] { tap(200, rowY(0, kL)); });
  step("Home goes to the launcher", View::Launcher, [] { home(); });
  tap(200, rowY(0, kL)); run(100);
  step("tap opens a book", View::Book, [] { tap(200, rowY(0, kS)); });
  shot("04-book");
  step("Right turns the page", View::Book, [] { press(7); });
  shot("05-book-page-2");
  step("Left turns back", View::Book, [] { press(0); });
  step("tap right half turns the page", View::Book, [] { tap(400, 500); });
  step("tap left half turns back", View::Book, [] { tap(100, 500); });

  // The pages together must hold the whole book.
  std::string all = pager.text;
  std::vector<size_t> starts{pager.starts[pager.idx]};
  while (pager.next < pager.total) { pagerNext(); all += pager.text; starts.push_back(pager.starts[pager.idx]); }
  // Compare with the source, ignoring how lines were broken.
  const auto words = [](const std::string& t) {
    std::string o;
    for (char c : t) {
      if (c == '\n' || c == '\r') c = ' ';
      if (c != ' ' || (!o.empty() && o.back() != ' ')) o += c;
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
  };
  static char expected[100000];
  copyDisplay(expected, book.c_str(), sizeof expected);
  const bool complete = words(all) == words(expected);
  char msg[80]; snprintf(msg, sizeof msg, "no text lost or repeated over %d pages", static_cast<int>(starts.size()));
  check(complete, msg);
  check(all.find('?') == std::string::npos && all.find("\"quoted\" caf\xC3\xA9") != std::string::npos, "quotes and accents are readable");
  pagerStart(starts[3]); saveProgress(); redraw(); run(50);
  step("swipe right leaves the book", View::Books, [] { swipe(80, 380, 400); });
  step("book reopens at the saved page", View::Book, [] { tap(200, rowY(0, kS)); });
  check(pager.starts[pager.idx] == starts[3], "saved position restored");
  step("previous page works after reopening", View::Book, [] { press(0); });
  check(pager.starts[0] < starts[3] && pager.next >= starts[3], "previous page joins up");
  for (int i = 0; i < 8; ++i) { pagerPrev(); }
  check(pager.starts[0] == 0, "can page back to the beginning");
  step("header arrow goes back", View::Books, [] { tap(30, 40); });
  step("Home goes to the launcher", View::Launcher, [] { home(); });

  step("tap opens Status", View::SysStatus, [] { tap(200, rowY(1, kL)); });
  shot("06-status");
  const uint32_t l = leftPresses, r = rightPresses;
  step("Left shows on Status", View::SysStatus, [] { press(0); });
  step("Right shows on Status", View::SysStatus, [] { press(7); });
  check(leftPresses == l + 1 && rightPresses == r + 1, "counters went up");
  step("Home leaves Status", View::Launcher, [] { home(); });

  step("tap opens Light", View::Light, [] { tap(200, rowY(2, kL)); });
  step("Right is brighter", View::Light, [] { press(7); });
  check(gLight == 40, "light is at 40%");
  shot("07-light");
  gPins[7] = LOW; std::this_thread::sleep_for(std::chrono::milliseconds(40)); gPins[7] = HIGH;
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  std::thread quick([] { for (int i = 0; i < 3; ++i) { delay(60); gPins[7] = LOW; delay(40); gPins[7] = HIGH; } });
  run(700); quick.join(); run(100);
  check(gLight == 80, "presses during a refresh are not lost");
  step("swipe right leaves Light", View::Launcher, [] { swipe(80, 380, 400); });

  step("holding power opens the menu", View::PowerMenu, [] { press(3, 900); });
  shot("08-power");
  step("Right moves in the menu", View::PowerMenu, [] { press(7); press(7); });
  step("power click on Cancel closes it", View::Launcher, [] { press(3); });
  step("holding power again", View::PowerMenu, [] { press(3, 900); });
  step("Home closes the menu", View::Launcher, [] { home(); });
  step("holding power again", View::PowerMenu, [] { press(3, 900); });
  step("tap Cancel", View::Launcher, [] { tap(200, rowY(2, kS)); });

  step("phone connects", View::Launcher, [] { linkUp = connectFlag = true; });
  step("phone pushes AI list", View::Launcher, [] {
    phone(R"({"t":"app","id":"ai","title":"AI","type":"list","items":[{"id":"work","label":"Work notes","sub":"thinking…"},{"id":"home","label":"Home 🏠 “lab”","sub":"idle"},{"id":"ops","label":"Nightly build watcher with a very long name","sub":"3 of 5 steps done, waiting for approval"}]})"); });
  step("phone pushes a status app", View::Launcher, [] {
    phone(R"({"t":"app","id":"build","title":"Build","type":"status","rows":[{"k":"State","v":"running"},{"k":"Step","v":"3 of 5"},{"k":"Current task","v":"Reviewing the pull request for the parser"}]})"); });
  shot("09-launcher-apps");
  step("phone opens the AI list", View::AppList, [] { phone(R"({"t":"open","id":"ai"})"); });
  shot("10-ai-list");
  fromDevice.clear();
  step("tapping a channel selects it", View::AppList, [] { tap(200, rowY(1, kS)); });
  check(!fromDevice.empty() && fromDevice.back().find("\"item\":\"home\"") != std::string::npos, "and tells the phone");
  step("phone pushes and opens a chat", View::AppText, [] {
    phone(R"({"t":"app","id":"chat","title":"Home lab","type":"text","body":"You: How’s the backup going?\n\nAI: It finished at 02:14. Three volumes were copied, and one was skipped because it hadn’t changed since yesterday."})");
    phone(R"({"t":"open","id":"chat"})"); });
  shot("11-chat");
  step("open chat updates live", View::AppText, [] { phone(R"({"t":"app","id":"chat","title":"Home lab","type":"text","body":"Updated"})"); });
  step("menu over a chat", View::PowerMenu, [] { press(3, 900); });
  step("chat removed behind the menu, then Cancel", View::Launcher, [] { phone(R"({"t":"rm","id":"chat"})"); run(50); tap(200, rowY(2, kS)); });
  step("status app opens", View::AppStatus, [] { phone(R"({"t":"open","id":"build"})"); });
  shot("12-status-app");
  step("Home", View::Launcher, [] { home(); });

  const int before = display.refreshes;
  phone(R"({"t":"file","op":"begin","name":"new.txt","size":60})");
  for (int i = 0; i < 20; ++i) { phone(R"({"t":"file","op":"data","b64":"YWJj"})"); run(20); }
  check(display.refreshes == before, "no refresh while a book transfers");
  step("book list updates once it is done", View::Launcher, [] { phone(R"({"t":"file","op":"end"})"); });
  check(display.refreshes == before + 1 && bookCount == 13, "one refresh, 13 books");
  step("phone disconnects", View::Launcher, [] { linkUp = false; dropFlag = true; });
  check(!strcmp(lastDisconnect, "phone closed"), "disconnect reason is readable");

  // Two quick taps: the second must not open something on the next screen.
  std::thread twice([] { place(200, rowY(0, kL)); for (int i = 0; i < 2; ++i) { gTouch.down = true; delay(40); gTouch.down = false; delay(60); } });
  run(900); twice.join();
  check(view == View::Books, "a double tap opens one screen only");
  home(); run(100);

  check(exitOf([] { press(3, 900); run(100); press(3); run(200); }) == "restart", "menu: Restart restarts");
  check(exitOf([] { tap(200, rowY(1, kS)); run(200); }) == "off", "menu: Power off releases the power latch");
  shot("13-off");
  printf("%d failures, %d refreshes (%d full)\n", failures, display.refreshes.load(), display.fulls.load());
  fflush(stdout);
  _Exit(failures ? 1 : 0);
}
