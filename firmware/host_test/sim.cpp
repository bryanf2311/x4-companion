// Runs the real firmware UI (src/main.cpp) against simulated hardware and checks
// what reaches the panel. Usage: sim <empty work dir>. Screens are saved as .pbm.
#include <fstream>
#include "../src/main.cpp"
#include "../src/crypto.h"

std::atomic<int> gPins[64];
SerialStub Serial;
Touch gTouch;
SdStub SdMan;
std::string gSdRoot;
int gLight = -1;
int gMarkedValid = 0;

// ---- network stub: the "store" is a folder on this computer ----
std::string gStoreDir;
std::string gToday;
std::vector<std::string> gAsked;
companion::NetConfig gNet{"", "", "https://store.test"};
namespace companion {
const char* bleStateText() { return "secured"; }
NetConfig netLoad() { return gNet; }
void netSave(const NetConfig& c) { gNet = c; }
std::vector<Network> gAir = {{"HomeNet", -45, false}, {"Cafe", -65, true}, {"Office", -80, false}};
std::string gAirPass = "Tr0ub4!r&x_9";
int gJoins = 0;
bool netScan(std::vector<Network>& out, std::string&) { out = gAir; return true; }
bool netJoin(const std::string& ssid, const std::string& pass, std::string& m) {
  gJoins++;
  for (const auto& n : gAir) {
    if (n.ssid == ssid && (n.open || pass == gAirPass)) { m = "192.168.1.20"; return true; }
  }
  m = "Could not join " + ssid + ". Check the password.";
  return false;
}
bool netConnect(std::string& m) { return netJoin(gNet.ssid, gNet.pass, m); }
void netOff() {}
static bool fetch(const std::string& full, std::string& body) {
  const std::string url = full.substr(0, full.find('?'));
  if (url.rfind("https://store.test/", 0) != 0) return false;
  std::ifstream f(gStoreDir + url.substr(18), std::ios::binary);
  if (!f) return false;
  body.assign(std::istreambuf_iterator<char>(f), {});
  return true;
}
bool netGet(const std::string& url, std::string& body, size_t max, int& status, std::string& err) {
  if (url == "https://letsencrypt.org/robots.txt") { status = 200; body = "User-agent: *"; return true; }
  gAsked.push_back(url);
  if (url.rfind("https://api.open-meteo.com/", 0) == 0) {
    const bool f = url.find("fahrenheit") != std::string::npos;
    status = 200;
    body = std::string("{\"current\":{\"temperature_2m\":") + (f ? "71.6" : "22.0") + ",\"weather_code\":2},\"daily\":{\"time\":[\"" + gToday +
           "\"],\"temperature_2m_max\":[" + (f ? "81" : "27") + "],\"temperature_2m_min\":[" + (f ? "64" : "18") +
           "],\"precipitation_probability_max\":[20]}}";
    return true;
  }
  if (url.rfind("https://geocoding-api.open-meteo.com/", 0) == 0) {
    status = 200;
    body = url.find("name=Austin") != std::string::npos
               ? R"({"results":[{"name":"Austin","latitude":43.67,"longitude":-92.97,"admin1":"Minnesota","country":"United States","country_code":"US"},{"name":"Austin","latitude":30.267,"longitude":-97.743,"admin1":"Texas","country":"United States","country_code":"US"}]})"
               : "{}";
    return true;
  }
  if (!fetch(url, body)) { status = 404; return true; }
  status = 200;
  if (body.size() > max) { err = "too large"; return false; }
  return true;
}
bool netDownload(const std::string& url, const char* path, size_t max, std::string& err) {
  std::string body;
  if (!fetch(url, body) || body.size() > max) { err = "download failed"; return false; }
  std::ofstream(gSdRoot + path, std::ios::binary) << body;
  return true;
}
bool netFirmware(const std::string& url, size_t size, const uint8_t* sig, size_t sigLen, void (*progress)(int), std::string& err) {
  std::string body;
  if (!fetch(url, body) || body.size() != size) { err = "download failed"; return false; }
  progress(50);
  uint8_t hash[32];
  Sha256 sha;
  sha.update(body.data(), body.size());
  sha.finish(hash);
  if (!verifySignature(hash, sig, sigLen)) { err = "signature is not valid"; return false; }
  return true;
}
}  // namespace companion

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
// From anywhere: the dashboard, then its Apps button.
void apps() { home(); run(100); tap(100, 748); run(120); }
template <typename F> std::string exitOf(F&& f) { try { f(); } catch (const Exit& e) { return e.why; } return "none"; }

int main(int, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  outDir = argv[1];
  gSdRoot = outDir + "/sd";
  gStoreDir = outDir + "/store";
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
  check(view == View::Home, "starts on the dashboard");
  shot("00-home-first-start");
  step("the Apps button opens the apps", View::Launcher, [] { tap(100, 748); });
  shot("01-launcher");

  step("Right moves the selection", View::Launcher, [] { press(7); });
  step("Left moves it back", View::Launcher, [] { press(0); });
  step("Home leaves Apps", View::Home, [] { home(); });
  step("Home on the dashboard does nothing", View::Home, [] { home(); }, false);
  step("Apps again", View::Launcher, [] { tap(100, 748); });
  step("tap opens Books", View::Books, [] { tap(200, rowY(0, kL)); });
  shot("02-books");
  for (int i = 0; i < 9; ++i) press(7);
  run(100);
  check(sel == 9 && listTop > 0, "list scrolls with the selection");
  shot("03-books-scrolled");
  step("swipe right goes back", View::Launcher, [] { swipe(80, 380, 400); });
  step("tap opens Books again", View::Books, [] { tap(200, rowY(0, kL)); });
  step("Home goes to the dashboard", View::Home, [] { home(); });
  apps(); tap(200, rowY(0, kL)); run(100);
  step("tap opens a book", View::Book, [] { tap(200, rowY(0, kS)); });
  shot("04-book");
  step("Right turns the page", View::Book, [] { press(7); });
  shot("05-book-page-2");
  step("Left turns back", View::Book, [] { press(0); });
  step("tap the right edge turns the page", View::Book, [] { tap(420, 500); });
  step("tap the left edge turns back", View::Book, [] { tap(60, 500); });

  // The pages together must hold the whole text.
  const auto squeeze = [](const std::string& t) {
    std::string o;
    for (char c : t) if (c != ' ' && c != '\n' && c != '\r' && c != '-') o += c;
    return o;
  };
  std::string all = epub.pageText();
  int pages = 1;
  while (epub.turn(1)) { redraw(); drawIfDirty(); all += " " + epub.pageText(); ++pages; }
  char msg[80]; snprintf(msg, sizeof msg, "no text lost or repeated over %d pages", pages);
  check(squeeze(all) == squeeze(book), msg);
  check(epub.percent() == 100, "the last page is 100%");
  epub.goPercent(30); redraw(); run(100);
  const int spot = epub.percent();
  const std::string there = epub.pageText();
  check(spot >= 25 && spot <= 40, "Go to 30% lands there");
  step("swipe right leaves the book", View::Books, [] { swipe(80, 380, 400); });
  step("book reopens at the saved page", View::Book, [] { tap(200, rowY(0, kS)); });
  check(epub.percent() == spot && epub.pageText() == there, "saved position restored");

  // ---- bookmarks ----
  step("tap the top right bookmarks the page", View::Book, [] { tap(440, 30); });
  check(epub.bookmarked() && epub.marks(kBookmarks).size() == 1, "bookmarked");
  shot("50-bookmarked");
  step("the middle opens the menu", View::BookMenu, [] { tap(240, 400); });
  shot("51-book-menu");
  step("Back closes it", View::Book, [] { tap(30, 40); });
  press(7); press(7);
  check(!epub.bookmarked(), "another page is not bookmarked");
  tap(240, 400);
  step("Bookmarks lists it", View::BookList, [] { tap(200, rowY(2, kS)); });
  shot("52-bookmarks");
  step("and jumps to it", View::Book, [] { tap(200, rowY(0, kS)); });
  check(epub.bookmarked() && epub.pageText() == there, "on the bookmarked page");

  // ---- highlights ----
  const auto holdAt = [](int x, int y) { place(x, y); gTouch.down = true; run(900); gTouch.down = false; run(60); };
  step("holding a sentence selects it", View::Book, [&] { holdAt(150, 300); });
  check(epub.selecting(), "selecting");
  shot("53-selecting");
  step("a tap further on stretches it", View::Book, [] { tap(300, 500); });
  step("Cancel drops it", View::Book, [] { tap(60, 30); });
  check(!epub.selecting() && epub.marks(kHighlights).empty(), "nothing saved");
  holdAt(150, 300);
  step("Highlight saves it", View::Book, [] { tap(350, 30); });
  check(!epub.selecting() && epub.marks(kHighlights).size() == 1 && outboxCount() == 1, "saved and waiting for the phone");
  const std::string said = epub.marks(kHighlights)[0].text;
  check(said.size() > 20 && squeeze(there).find(squeeze(said)) != std::string::npos, "the highlight is the page's own words");
  printf("      highlighted: %s\n", said.c_str());
  check(epub.highlightAt(150, 300) == epub.marks(kHighlights)[0].id, "and is found under the finger");
  shot("54-highlighted");
  {
    std::lock_guard<std::mutex> g(bleM); fromDevice.clear();
  }
  linkUp = connectFlag = true; run(100);
  phone("{\"t\":\"ping\",\"relay\":true}");
  run(200);
  uint32_t id = 0;
  {
    std::lock_guard<std::mutex> g(bleM);
    for (const std::string& l : fromDevice) {
      JsonDocument d;
      if (!deserializeJson(d, l) && std::string(d["t"] | "") == "highlight") {
        id = d["id"];
        check(std::string(d["text"] | "") == said && std::string(d["cat"] | "") == "articles", "the phone gets the highlight");
      }
    }
  }
  check(id != 0, "sent on connect");
  phone("{\"t\":\"hl_ack\",\"id\":" + std::to_string(id) + ",\"ok\":false}");
  run(100);
  check(outboxCount() == 1, "kept when Readwise did not take it");
  phone("{\"t\":\"hl_ack\",\"id\":" + std::to_string(id) + ",\"ok\":true}");
  run(100);
  check(outboxCount() == 0 && epub.marks(kHighlights).size() == 1, "cleared from the queue once it has");
  linkUp = false; dropFlag = true; run(100);
  step("holding a highlight offers to remove it", View::Book, [&] { holdAt(150, 300); });
  shot("55-remove-highlight");
  step("Remove highlight", View::Book, [] { tap(350, 30); });
  check(epub.marks(kHighlights).empty() && epub.highlightAt(150, 300) == 0, "gone");

  // ---- text settings ----
  tap(240, 400);
  step("Text settings", View::BookStyle, [] { tap(200, rowY(5, kS)); });
  step("bigger text", View::BookStyle, [] { tap(200, rowY(0, kS)); });
  shot("56-text-settings");
  check(readerStyle.size == 3, "size kept");
  tap(30, 40);
  step("back to the page", View::Book, [] { tap(30, 40); });
  check(abs(epub.percent() - spot) <= 8 && !epub.error(), "about the same place at the new size");
  shot("57-large-text");
  readerStyle = ReaderStyle{};
  reopenBook(); redraw(); run(100);

  step("header arrow goes back", View::Books, [] { tap(30, 40); });
  step("Home goes to the dashboard", View::Home, [] { home(); });
  apps();

  step("tap opens Settings", View::Settings, [] { tap(200, rowY(3, kL)); });
  shot("06-settings");
  step("tap opens Status", View::SysStatus, [] { tap(200, rowY(0, kS)); });
  shot("06-status");
  const uint32_t l = leftPresses, r = rightPresses;
  step("Left shows on Status", View::SysStatus, [] { press(0); });
  step("Right shows on Status", View::SysStatus, [] { press(7); });
  check(leftPresses == l + 1 && rightPresses == r + 1, "counters went up");
  step("Home leaves Status", View::Home, [] { home(); });
  apps();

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
  step("Home closes the menu", View::Home, [] { home(); });
  apps();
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
  step("Home", View::Home, [] { home(); });
  apps();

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
  apps();

  // ---- store ----
  gNet.ssid = "HomeNet"; gNet.pass = companion::gAirPass;
  linkUp = true; connectFlag = true; run(100);
  apps();
  step("Store lists the catalog", View::Store, [] { tap(200, rowY(1, kL)); });
  check(catalogCount >= 1 && !strcmp(catalog[0].id, "hello") && !strcmp(catalogState(catalog[0]), "Install"),
        "Hello World is offered");
  shot("15-store");
  step("selecting installs it", View::Store, [] { tap(200, rowY(0, kS)); });
  check(installedCount == 1 && !strcmp(catalogState(catalog[0]), "Installed"), "installed and signature accepted");
  shot("16-store-installed");
  static const auto sentContains = [](const char* what) {
    std::lock_guard<std::mutex> g(bleM);
    for (const auto& l : fromDevice) if (l.find(what) != std::string::npos) return true;
    return false;
  };
  static const auto clearSent = [] { std::lock_guard<std::mutex> g(bleM); fromDevice.clear(); };
  clearSent();
  step("selecting it again opens it", View::App, [] { tap(200, rowY(0, kS)); });
  check(lua.error().empty(), lua.error().empty() ? "Hello World runs" : lua.error().c_str());
  check(sentContains("app_open"), "phone is told the app opened");
  shot("17-hello");
  step("Right changes the greeting", View::App, [] { press(7); });
  step("iPhone button asks the phone", View::App, [] { tap(200, 610); });
  check(sentContains("app_msg") && sentContains("\"ask\":\"hello\""), "phone gets the question");
  step("phone answers", View::App, [] { phone(R"({"t":"app_msg","id":"hello","data":{"text":"Hello #1 at 12:00, online"}})"); });
  step("internet button fetches", View::App, [] { tap(200, 700); });
  shot("18-hello-used");
  step("About page", View::App, [] { tap(240, 772); });
  shot("19-hello-about");
  step("swipe back returns to the first page", View::App, [] { swipe(80, 380, 400); });
  step("menu over the app", View::PowerMenu, [] { press(3, 900); });
  step("Cancel returns to the app", View::App, [] { tap(200, rowY(2, kS)); });
  clearSent();
  step("swipe back leaves the app", View::Launcher, [] { swipe(80, 380, 400); });
  check(sentContains("app_close") && !appOpen, "phone is told the app closed");
  { std::ifstream f(gSdRoot + "/apps-data/hello.json"); std::string d((std::istreambuf_iterator<char>(f)), {});
    check(d.find("\"greeting\":2") != std::string::npos && d.find("\"opens\":1") != std::string::npos, "app data was saved"); }
  shot("20-launcher-with-app");
  step("installed app opens from the launcher", View::App, [] { tap(200, rowY(4, kL)); });
  step("Home leaves it", View::Home, [] { home(); });
  apps();
  step("phone runs it", View::App, [] { phone(R"({"t":"run","id":"hello"})"); });
  step("phone uninstalls it while open", View::Launcher, [] { phone(R"({"t":"uninstall","id":"hello"})"); });
  check(installedCount == 0, "app is gone");

  // Sideload over Bluetooth, then a tampered copy.
  std::ifstream xf(gStoreDir + "/apps/hello-1.0.0.xte", std::ios::binary);
  std::string xte((std::istreambuf_iterator<char>(xf)), {});
  const auto push = [](const std::string& data) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    phone("{\"t\":\"file\",\"op\":\"begin\",\"kind\":\"app\",\"name\":\"hello.xte\",\"size\":" + std::to_string(data.size()) + "}");
    for (size_t at = 0; at < data.size(); at += 384) {
      const std::string c = data.substr(at, 384);
      std::string b;
      for (size_t i = 0; i < c.size(); i += 3) {
        uint32_t v = 0;
        for (int j = 0; j < 3; ++j) v = v << 8 | (i + j < c.size() ? static_cast<uint8_t>(c[i + j]) : 0);
        for (int j = 0; j < 4; ++j) b += i + j > c.size() ? '=' : k[v >> (18 - 6 * j) & 63];
      }
      phone("{\"t\":\"file\",\"op\":\"data\",\"b64\":\"" + b + "\"}");
    }
    phone("{\"t\":\"file\",\"op\":\"end\"}");
    run(900);
  };
  std::string bad = xte; bad[200] ^= 1;
  push(bad);
  check(installedCount == 0 && sentContains("signature is not valid"), "tampered bundle is refused");
  push(xte);
  check(installedCount == 1, "bundle pushed over Bluetooth installs");

  // ---- deleting an installed app ----
  apps();
  static const auto hold = [](int x, int y) { place(x, y); gTouch.down = true; run(900); gTouch.down = false; run(80); };
  step("long press on a built-in does nothing", View::Launcher, [] { hold(200, rowY(0, kL)); }, false);
  step("long press on an app asks", View::DeleteApp, [] { hold(200, rowY(4, kL)); });
  shot("29-delete");
  check(sel == 1, "Cancel is selected to start with");
  step("Cancel keeps it", View::Launcher, [] { tap(200, rowY(1, kS)); });
  check(installedCount == 1, "still installed");
  step("ask again", View::DeleteApp, [] { hold(200, rowY(4, kL)); });
  step("Delete removes it", View::Launcher, [] { tap(200, rowY(0, kS)); });
  check(installedCount == 0 && !std::filesystem::exists(gSdRoot + "/apps/hello") &&
        !std::filesystem::exists(gSdRoot + "/apps-data/hello.json"), "app and its data are gone");
  push(xte);
  check(installedCount == 1, "and it can be installed again");

  // ---- internet through the phone ----
  {
    static std::string body;
    for (int i = 0; i < 40000; ++i) body += static_cast<char>(i * 31 % 251);
    static std::atomic<int> mode{0}, maxUnacked{0};
    static std::atomic<bool> stop{false};
    std::thread fake([] {  // behaves like NetRelay.swift
      static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      size_t offset = 0; int sent = 0, acked = 0; bool active = false; std::string id;
      while (!stop) {
        std::string line;
        { std::lock_guard<std::mutex> g(bleM); if (!fromDevice.empty()) { line = fromDevice.front(); fromDevice.erase(fromDevice.begin()); } }
        JsonDocument d;
        if (!line.empty() && !deserializeJson(d, line)) {
          const std::string t = d["t"] | "";
          if (t == "net") {
            id = std::to_string(d["id"].as<int>());
            offset = 0; sent = acked = 0; active = true;
            if (mode == 1) { phone("{\"t\":\"neterr\",\"id\":" + id + ",\"err\":\"no signal\"}"); active = false; }
            else {
              phone("{\"t\":\"ping\",\"relay\":true}");  // something else arriving meanwhile
              phone("{\"t\":\"netr\",\"id\":" + id + ",\"status\":200,\"size\":" + std::to_string(body.size()) + "}");
            }
          } else if (t == "netack") acked = d["seq"].as<int>();
          else if (t == "netcancel") active = false;
        }
        while (active && offset < body.size() && sent - acked < 6) {
          const std::string c = body.substr(offset, 690);
          std::string b;
          for (size_t i = 0; i < c.size(); i += 3) {
            uint32_t v = 0;
            for (int j = 0; j < 3; ++j) v = v << 8 | (i + j < c.size() ? static_cast<uint8_t>(c[i + j]) : 0);
            for (int j = 0; j < 4; ++j) b += i + j > c.size() ? '=' : k[v >> (18 - 6 * j) & 63];
          }
          const std::string l = "{\"t\":\"netd\",\"id\":" + id + ",\"seq\":" + std::to_string(sent) + ",\"b64\":\"" + b + "\"}";
          if (l.size() > 1023) printf("FAIL  relay line too long\n");
          phone(l);
          offset += c.size(); ++sent;
          maxUnacked = std::max(maxUnacked.load(), sent - acked);
        }
        if (active && offset >= body.size()) { phone("{\"t\":\"nete\",\"id\":" + id + "}"); active = false; }
        delay(1);
      }
    });
    { std::lock_guard<std::mutex> g(bleM); fromDevice.clear(); toDevice.clear(); }
    linkUp = true;
    companion::relaySetCapable(true);
    std::string got, err;
    int status = 0;
    const auto sink = [&](const uint8_t* d, size_t n, size_t) { got.append(reinterpret_cast<const char*>(d), n); return true; };
    check(companion::relayFetch("https://example.test/a", 100000, status, err, sink) && status == 200 && got == body,
          "40 KB arrives intact through the phone");
    check(maxUnacked <= 6, "never more than 6 lines in flight");
    companion::Line held;
    check(companion::relayTakeDeferred(held) && strstr(held.text, "ping"), "other lines are kept for later");
    got.clear();
    check(!companion::relayFetch("https://example.test/a", 1000, status, err, sink) && err == "file is too large", "size limit holds");
    mode = 1;
    check(!companion::relayFetch("https://example.test/a", 100000, status, err, sink) && err == "no signal", "phone errors are shown");
    mode = 0;
    companion::relayCancelled = [] { return true; };
    check(!companion::relayFetch("https://example.test/a", 100000, status, err, sink) && err == "cancelled", "Home can cancel");
    companion::relayCancelled = homePressedWhileBusy;
    linkUp = false;
    check(!companion::relayFetch("https://example.test/a", 100000, status, err, sink) && !companion::relayAvailable(), "needs the phone");
    stop = true;
    fake.join();
    { std::lock_guard<std::mutex> g(bleM); fromDevice.clear(); toDevice.clear(); }
    while (companion::relayTakeDeferred(held)) {}
    linkUp = true;
  }

  // ---- settings and update ----
  gNet.ssid.clear(); gNet.pass.clear(); companion::gJoins = 0;
  apps();
  step("Settings", View::Settings, [] { tap(200, rowY(3, kL)); });
  // Taps a key by its label, switching layers as a person would.
  static const auto key = [](const std::string& label) {
    int x = 0, y = 0;
    const auto press = [&](const char* l) { if (!keyboard.find(l, x, y)) return false; tap(x, y); return true; };
    if (keyboard.find(label.c_str(), x, y)) { tap(x, y); return true; }
    for (const char* change : {"123", "#+=", "abc", "Aa", "123", "#+=", "abc", "Aa"}) {
      if (!press(change)) continue;
      if (press(label.c_str())) return true;
    }
    return false;
  };
  static const auto type = [](const std::string& t) {
    for (char c : t) if (!key(c == ' ' ? "space" : std::string(1, c))) return false;
    return true;
  };

  step("Wi-Fi lists networks", View::Wifi, [] { tap(200, rowY(1, kS)); });
  check(networks.size() == 3 && currentListCount() == 4, "three networks and Scan again");
  shot("21-wifi");
  step("secured network asks for the password", View::Keyboard, [] { tap(200, rowY(0, kS)); });
  shot("22-keyboard");
  step("short password is refused", View::Keyboard, [] { type("abc"); key("Join"); });
  check(tooShort && companion::gJoins == 0, "and says why");
  step("swipe back returns to the list", View::Wifi, [] { swipe(80, 380, 400); });
  step("password screen again", View::Keyboard, [] { tap(200, rowY(0, kS)); });
  check(type("wrongpass1") && keyboard.text() == "wrongpass1", "typing works");
  step("wrong password is reported", View::Wifi, [] { key("Join"); });
  check(gNet.ssid.empty() && strstr(wifiNote, "Check the password"), "nothing saved");
  shot("23-wifi-wrong");
  step("try again", View::Keyboard, [] { tap(200, rowY(0, kS) + 52); });
  check(type("Tr0ub4!r&x_9"), "capitals, digits and symbols can all be typed");
  check(keyboard.text() == "Tr0ub4!r&x_9", keyboard.text().c_str());
  step("Show reveals it", View::Keyboard, [] { key("Show"); });
  shot("24-keyboard-shown");
  step("Del removes one", View::Keyboard, [] { key("Del"); });
  type("9");
  step("right password joins", View::Wifi, [] { key("Join"); });
  check(gNet.ssid == "HomeNet" && gNet.pass == "Tr0ub4!r&x_9", "saved after joining");
  check(currentListCount() == 5, "Forget is offered");
  shot("25-wifi-joined");
  {
    companion::Keyboard all;
    all.start("", 200, false, "Save");
    std::string typed;
    for (char c = 32; c < 127; ++c) {
      const std::string label = c == ' ' ? "space" : std::string(1, c);
      int x, y;
      bool found = all.find(label.c_str(), x, y);
      for (const char* change : {"123", "#+=", "abc", "Aa", "123", "#+=", "abc", "Aa"}) {
        if (found) break;
        if (all.find(change, x, y)) all.tap(x, y);
        found = all.find(label.c_str(), x, y);
      }
      if (found && all.find(label.c_str(), x, y)) { all.tap(x, y); typed += c; }
    }
    std::string every; for (char c = 32; c < 127; ++c) every += c;
    check(all.text() == every && typed == every, "every printable ASCII character has a key");
  }
  step("open network joins without a password", View::Wifi, [] { tap(200, rowY(1, kS) + 52); });
  check(gNet.ssid == "Cafe" && gNet.pass.empty(), "open network saved");
  step("Forget saved network", View::Wifi, [] { tap(200, rowY(4, kS) + 52); });
  check(gNet.ssid.empty(), "forgotten");
  step("header arrow to Settings", View::Settings, [] { tap(30, 40); });
  step("store address opens the keyboard", View::Keyboard, [] { tap(200, rowY(2, kS)); });
  check(keyboard.text() == "https://store.test", "prefilled");
  shot("26-store-address");
  step("Save", View::Settings, [] { type("/x/"); key("Save"); });
  check(gNet.store == "https://store.test/x", "saved without the trailing slash");
  step("edit it back", View::Keyboard, [] { tap(200, rowY(2, kS)); });
  step("and save", View::Settings, [] { key("Del"); key("Del"); key("Save"); });
  check(gNet.store == "https://store.test", "restored");
  step("Settings shows it", View::Settings, [] { press(0); });
  shot("27-settings");
  check(timeoutMinutes == 5, "screen timeout defaults to 5 minutes");
  step("tap changes the timeout", View::Settings, [] { tap(200, rowY(3, kS)); });
  check(timeoutMinutes == 10, "next choice is 10 minutes");
  for (int i = 0; i < 5; ++i) tap(200, rowY(3, kS));
  run(100);
  check(timeoutMinutes == 5, "choices cycle through Never back to 5");
  gNet.ssid = "HomeNet"; gNet.pass = companion::gAirPass;
  step("update screen offers the new version", View::Update, [] { tap(200, rowY(4, kS)); });
  check(!strcmp(offered.version, "9.0.0"), "9.0.0 offered");
  shot("22-update");
  check(exitOf([] { tap(200, rowY(0, kS)); run(300); }) == "restart", "update installs and restarts");
  check(gMarkedValid == 1, "running firmware was marked good first");
  busyTitle = nullptr; setView(View::Launcher); redraw(); run(100);

  timeoutMinutes = 1;
  lastActivityMs = millis() - 59000;
  check(exitOf([] { run(400); }) == "none", "stays awake before the timeout");
  lastActivityMs = millis() - 61000;
  check(exitOf([] { run(400); }) == "sleep", "sleeps after the timeout, keeping power latched");
  xSemaphoreGive(i2cLock);  // a real sleep never returns, so hand the touch panel back
  shot("28-asleep");
  idleAsleep = false;
  timeoutMinutes = 0;
  lastActivityMs = millis() - 3600000;
  setView(View::Launcher); redraw();
  check(exitOf([] { run(400); }) == "none", "Never means never");
  // ---- dashboard ----
  {
    const time_t local = time(nullptr) - 6 * 3600;
    struct tm tm{};
    gmtime_r(&local, &tm);
    char day[16];
    strftime(day, sizeof day, "%Y-%m-%d", &tm);
    gToday = day;
  }
  linkUp = false;
  dset = DashSettings{}; dashSaveSettings(dset); weather = Weather{};
  gNet.ssid = "HomeNet"; gNet.pass = companion::gAirPass;
  home(); run(100);
  check(view == View::Home && dashShown.cards.empty(), "no town yet: the dashboard shows only the hint");
  shot("33-home-empty");
  gAsked.clear();
  phone("{\"t\":\"dash\",\"town\":{\"name\":\"Austin, Texas\",\"lat\":30.267,\"lon\":-97.743},\"time\":" +
        std::to_string(time(nullptr)) + ",\"offset\":-21600}");
  lastInputMs = millis() - 5000;
  run(1500);
  check(weather.valid && weather.temp == 72, "weather fetched once the town arrives");
  check(!gAsked.empty() && gAsked[0].find("api.open-meteo.com") != std::string::npos, "it asked open-meteo");
  check(dashProblem.empty(), dashProblem.empty() ? "no problem reported" : dashProblem.c_str());
  shot("30-home");
  check(dashShown.cards.size() == 1, "the weather card is shown");
  step("tapping the weather opens it", View::Detail, [] { tap(200, dashShown.cards[0].rect.y + 40); });
  shot("34-weather");
  step("swipe back to the dashboard", View::Home, [] { swipe(80, 380, 400); });
  step("Left and Right do nothing on the dashboard", View::Home, [] { press(7); }, false);
  step("Keep reading opens the last book", View::Book, [] { tap(350, 748); });
  step("and back goes to the dashboard", View::Home, [] { swipe(80, 380, 400); });
  step("Apps opens the apps", View::Launcher, [] { tap(100, 748); });
  step("swipe on Apps goes home", View::Home, [] { swipe(80, 380, 400); });

  // The last weather is what appears straight after waking.
  weather = Weather{};
  loadDashCache();
  check(weather.valid && dset.hasTown(), "weather comes back from the SD card");

  // Refreshes only while it is open, and only when the last one is three hours old.
  gAsked.clear();
  dashTriedAt = millis() - 3 * 3600000u - 1000;
  lastInputMs = millis() - 5000;
  run(1500);
  check(!gAsked.empty(), "refreshes after three hours while it is open");
  gAsked.clear();
  dashTriedAt = millis();
  lastInputMs = millis() - 5000;
  run(1500);
  check(gAsked.empty(), "and not again straight away");

  // A failed update keeps the last weather.
  gNet.ssid = "Elsewhere";
  const int joins = companion::gJoins;
  refreshDashboard(true); run(100);
  check(companion::gJoins == joins && dashProblem == "No Wi-Fi or iPhone nearby.", "away from Wi-Fi it does not try to join");
  check(weather.valid, "and keeps the last weather");
  shot("35-home-offline");
  gNet.ssid = "HomeNet";
  refreshDashboard(true); run(100);
  check(dashProblem.empty(), "recovers");

  // Settings.
  apps();
  step("Settings", View::Settings, [] { tap(200, rowY(3, kL)); });
  step("Dashboard settings", View::DashSettings, [] { tap(200, rowY(5, kS)); });
  shot("36-dash-settings");
  check(currentListCount() == 4, "four settings: update, town, temperature, while asleep");
  step("Celsius", View::DashSettings, [] { tap(200, rowY(2, kS)); });
  check(!dset.fahrenheit && !dashLoadSettings().fahrenheit, "switched and saved");
  step("town opens the keyboard", View::Keyboard, [] { tap(200, rowY(1, kS)); });
  for (int i = 0; i < 20; ++i) key("Del");
  check(type("Austin, Texas"), "a town can be typed");
  shot("37-town");
  step("Find", View::DashSettings, [] { key("Find"); });
  check(dset.lat == "30.27" && dset.town == "Austin, Texas", "picks the region asked for");
  check(weather.valid && !weather.fahrenheit && weather.temp == 22, "weather in Celsius");
  step("unknown town", View::Keyboard, [] { tap(200, rowY(1, kS)); });
  for (int i = 0; i < 20; ++i) key("Del");
  type("Zzz");
  step("says so", View::DashSettings, [] { key("Find"); });
  check(dset.town == "Austin, Texas" && strstr(updateNote, "No town"), "and keeps the old one");
  step("while asleep: plain screen", View::DashSettings, [] { tap(200, rowY(3, kS)); });
  check(!dset.sleepShowsDash, "saved");
  step("and back to the dashboard", View::DashSettings, [] { tap(200, rowY(3, kS)); });
  check(dset.sleepShowsDash, "showing the dashboard again");
  step("Update now", View::Home, [] { tap(200, rowY(0, kS)); });
  check(weather.valid && dashProblem.empty(), "update now fetches");

  // An old iPhone that still sends a brief code is answered, and the code is ignored.
  clearSent();
  phone(R"({"t":"dash","code":"abcdefghjkmnpqrstuvw"})");
  run(100);
  check(sentContains("\"ok\":true"), "an old iPhone's brief code is accepted and ignored");

  // The iPhone connects late: the update that failed runs when it says hello.
  linkUp = false; companion::relaySetCapable(false);
  gNet.ssid = "Elsewhere";
  refreshDashboard(true); run(100);
  check(!dashProblem.empty(), "no way online yet");
  dashPending = false;
  gNet.ssid = "HomeNet";
  linkUp = true; connectFlag = true; phone(R"({"t":"ping","relay":true})");
  lastInputMs = millis() - 5000; run(1500);
  check(dashProblem.empty(), "updates once the iPhone says hello");
  companion::relaySetCapable(false);

  // Sleeping.
  linkUp = false;
  timeoutMinutes = 1;
  lastActivityMs = millis() - 61000;
  check(exitOf([] { run(400); }) == "sleep" && view == View::Home && dashAsleep, "idle sleep leaves the dashboard up");
  xSemaphoreGive(i2cLock);
  shot("38-asleep-dashboard");
  dashAsleep = false; idleAsleep = false; lastActivityMs = millis();
  setView(View::Launcher); redraw(); run(100);
  check(exitOf([] { press(3); run(200); }) == "sleep" && view == View::Home && dashAsleep, "power click does too");
  xSemaphoreGive(i2cLock);
  dashAsleep = false; lastActivityMs = millis();
  dset.sleepShowsDash = false; dashSaveSettings(dset);
  setView(View::Home); redraw(); run(100);
  check(exitOf([] { press(3); run(200); }) == "sleep" && view == View::Off, "a plain screen when asked");
  xSemaphoreGive(i2cLock);
  shot("39-asleep-plain");
  idleAsleep = false; dset.sleepShowsDash = true; dashSaveSettings(dset);

  // ---- EPUB books ----
  {
    const auto open = [](const char* name) {
      setView(View::Books); refreshBooks(); redraw(); run(100);
      for (int i = 0; i < bookCount; ++i) if (!strcmp(bookNames[i], name)) openBook(i);
      run(200);
    };
    const auto put = [](const char* name) {
      std::filesystem::copy_file(outDir + "/epubs/" + name, gSdRoot + "/books/" + name,
                                 std::filesystem::copy_options::overwrite_existing);
    };
    for (auto& e : std::filesystem::directory_iterator(gSdRoot + "/books"))
      if (e.is_regular_file()) std::filesystem::remove(e.path());
    for (const char* n : {"good.epub", "torn.epub", "drm.epub", "junk.epub"}) put(n);

    open("good.epub");
    check(view == View::Book && epub.isOpen() && !epub.error(), "an EPUB opens");
    check(!strcmp(epub.title(), "A Test Book"), "with its own title");
    shot("40-epub");
    step("Right turns an EPUB page", View::Book, [] { press(7); });
    shot("41-epub-page-2");
    step("Left turns back", View::Book, [] { press(0); });
    step("Left on the first page stays put", View::Book, [] { press(0); }, false);
    step("tap the right edge turns the page", View::Book, [] { tap(420, 500); });
    int pages = 2, last = 0;
    bool rising = true;
    while (true) {
      const int before = display.refreshes;
      press(7); run(60);
      if (display.refreshes == before) break;
      rising = rising && epub.percent() >= last;
      last = epub.percent();
      ++pages;
    }
    check(pages > 4 && rising && last == 100 && !epub.error(), "pages run to the end, across chapters, to 100%");
    shot("42-epub-last-page");
    step("Left goes back over the empty chapter", View::Book, [] { press(0); });
    const int saved = epub.percent();
    step("leaving goes to Books", View::Books, [] { swipe(80, 380, 400); });
    check(!epub.isOpen(), "and gives the memory back");
    open("good.epub");
    check(epub.percent() == saved, "it reopens at the saved place");
    step("the power menu over a book", View::PowerMenu, [] { press(3, 900); });
    step("Cancel returns to the same page", View::Book, [] { tap(200, rowY(2, kS)); });
    check(epub.isOpen() && epub.percent() == saved, "still open there");
    check(std::filesystem::exists(gSdRoot + "/books/.cache/good.epub"), "pages are cached on the card");

    open("good.epub");
    check(epub.tocCount() == 2, "the contents are read");
    tap(240, 400);
    step("Contents", View::BookList, [] { tap(200, rowY(0, kS)); });
    shot("58-contents");
    step("an entry jumps there", View::Book, [] { tap(200, rowY(1, kS)); });
    check(epub.pageText().find("The end of the book.") != std::string::npos, "at the second chapter");

    open("torn.epub");
    check(!epub.error(), "a book with a damaged chapter opens");
    press(7); run(100);
    check(epub.error() != nullptr && view == View::Book, "the damaged chapter says so");
    shot("43-epub-damaged-chapter");
    press(7); run(100);
    check(!epub.error() && epub.percent() == 100, "and can be paged past");
    press(0); run(100);
    check(epub.error() != nullptr, "and back");
    press(0); run(100);
    check(!epub.error(), "to the chapter before it");

    open("drm.epub");
    check(epub.error() && strstr(epub.error(), "DRM"), "a protected book is explained");
    shot("44-epub-drm");
    step("a turn does nothing there", View::Book, [] { press(7); }, false);
    open("junk.epub");
    check(epub.error() != nullptr, "junk is refused");
    step("and Back still works", View::Books, [] { tap(30, 40); });

    // Sent from the phone.
    std::ifstream in(outDir + "/epubs/good.epub", std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), {});
    linkUp = connectFlag = true; run(100);
    phone("{\"t\":\"file\",\"op\":\"begin\",\"name\":\"sent.epub\",\"size\":" + std::to_string(data.size()) + "}");
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t at = 0; at < data.size(); at += 384) {
      const std::string c = data.substr(at, 384);
      std::string b;
      for (size_t i = 0; i < c.size(); i += 3) {
        uint32_t v = 0;
        for (int j = 0; j < 3; ++j) v = v << 8 | (i + j < c.size() ? static_cast<uint8_t>(c[i + j]) : 0);
        for (int j = 0; j < 4; ++j) b += i + j > c.size() ? '=' : k[v >> (18 - 6 * j) & 63];
      }
      phone("{\"t\":\"file\",\"op\":\"data\",\"b64\":\"" + b + "\"}");
      run(20);
    }
    phone("{\"t\":\"file\",\"op\":\"end\"}");
    run(200);
    open("sent.epub");
    check(epub.isOpen() && !epub.error(), "an EPUB sent from the phone opens");
    linkUp = false; dropFlag = true; run(100);
    setView(View::Launcher); redraw(); run(100);
  }

  timeoutMinutes = 5; lastActivityMs = millis();
  setView(View::Launcher); redraw(); run(100);
  check(exitOf([] { press(3, 900); run(100); press(3); run(200); }) == "restart", "menu: Restart restarts");
  check(exitOf([] { tap(200, rowY(1, kS)); run(200); }) == "off", "menu: Power off releases the power latch");
  shot("13-off");
  printf("%d failures, %d refreshes (%d full)\n", failures, display.refreshes.load(), display.fulls.load());
  fflush(stdout);
  _Exit(failures ? 1 : 0);
}
