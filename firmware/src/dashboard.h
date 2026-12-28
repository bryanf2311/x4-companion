// The home screen: a morning brief (made on the server, encrypted) and the weather
// (fetched by the X4 itself). This file holds the data, its storage and the drawing;
// main.cpp decides when to fetch.
#pragma once
#include <FreeInkUI.h>

#include <cstdint>
#include <string>
#include <vector>

namespace companion {

constexpr size_t kMaxBriefBytes = 20 * 1024;
constexpr int kDashMaxPages = 4;

struct DashRow {
  std::string label, text;
};

struct DashWidget {
  enum class Type : uint8_t { List, Stat, Text } type = Type::Text;
  std::string title, value, text, detail;
  std::vector<DashRow> rows;
  bool check = false;  // draw checkboxes instead of labels
  int more = 0;        // "+9 more"
};

struct Brief {
  bool valid = false;
  int64_t generated = 0;  // Unix seconds, UTC
  std::string date;       // YYYY-MM-DD, the day it was written for
  std::string headline;
  std::vector<DashWidget> widgets;
};

struct Weather {
  bool valid = false;
  std::string date;
  int temp = 0, high = 0, low = 0, rain = 0, code = 0;
  bool fahrenheit = true;
};

struct DashSettings {
  std::string code;  // decrypts the brief; comes from the iPhone
  std::string town;  // what the weather card calls the place
  std::string lat, lon;
  bool fahrenheit = true;
  int morning = 6 * 60;  // minutes after midnight: when the server writes the brief
  bool sleepShowsDash = true;
  bool hasTown() const { return !town.empty() && !lat.empty() && !lon.empty(); }
};

DashSettings dashLoadSettings();
void dashSaveSettings(const DashSettings& s);

// The code as stored: 20 lower-case letters, or "" if `text` is not a code.
std::string normalizeCode(const std::string& text);
// Where on the store the brief for this code lives.
std::string briefPath(const std::string& code, int morning);
// Decrypts and reads a brief. On failure `why` is set and `out` is left alone.
bool openBrief(const std::string& blob, const std::string& code, Brief& out, std::string& why);
bool parseBrief(const std::string& json, Brief& out);

std::string weatherUrl(const DashSettings& s);
bool parseWeather(const std::string& json, bool fahrenheit, Weather& out);
std::string geocodeUrl(const std::string& typed);
// Picks the place the user meant. `typed` may be "Town" or "Town, State or Country".
bool parseGeocode(const std::string& json, const std::string& typed, std::string& town, std::string& lat,
                  std::string& lon);
const char* weatherName(int code);

// ---------- drawing ----------

struct DashTime {
  bool known = false;  // the clock has been set by the iPhone or a download
  int64_t now = 0;     // Unix seconds, UTC
  int offset = 0;      // seconds east of UTC
};

struct DashView {
  const Brief* brief;
  const Weather* weather;
  const DashSettings* settings;
  DashTime time;
  int battery = -1;
  bool linked = false;
  bool updating = false;
  bool asleep = false;   // drawn once before deep sleep
  bool hasBook = false;  // "Keep reading" is offered
  const char* problem = nullptr;  // why the last update failed
};

// Something that can be tapped. widget: index into brief->widgets, or one of these.
constexpr int kDashWeather = -1;
struct DashCard {
  freeink::ui::Rect rect;
  int widget;
};

struct DashLayout {
  std::vector<DashCard> cards;  // on this page
  int page = 0, pages = 1;
  freeink::ui::Rect header{}, apps{}, reading{};
};

// Draws the home screen and returns what can be tapped. `page` is clamped.
DashLayout drawDashboard(freeink::ui::DrawTarget& t, const DashView& v, int page);

// Title and full text of one widget (or the weather), for the reading view.
std::string dashDetail(const DashView& v, int widget, std::string& title);

}  // namespace companion
