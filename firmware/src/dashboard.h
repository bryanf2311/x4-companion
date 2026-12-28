// The home screen: the date, the weather and, later, the widgets of installed apps.
// dashboard.cpp draws it; main.cpp decides when to fetch.
#pragma once
#include <FreeInkUI.h>

#include <cstdint>
#include <string>
#include <vector>

namespace companion {

struct Weather {
  bool valid = false;
  std::string date;
  int temp = 0, high = 0, low = 0, rain = 0, code = 0;
  bool fahrenheit = true;
};

struct DashSettings {
  std::string town;  // what the weather card calls the place
  std::string lat, lon;
  bool fahrenheit = true;
  bool sleepShowsDash = true;  // false: a plain "Asleep" screen instead
  bool hasTown() const { return !town.empty() && !lat.empty() && !lon.empty(); }
};

DashSettings dashLoadSettings();
void dashSaveSettings(const DashSettings& s);

std::string weatherUrl(const DashSettings& s);
bool parseWeather(const std::string& json, bool fahrenheit, Weather& out);
std::string geocodeUrl(const std::string& typed);
// Picks the place the user meant. `typed` may be "Town" or "Town, State or Country".
bool parseGeocode(const std::string& json, const std::string& typed, std::string& town, std::string& lat,
                  std::string& lon);
const char* weatherName(int code);

// ---------- drawing ----------

struct DashTime {
  bool known = false;  // the clock has been set by the iPhone
  int64_t now = 0;     // Unix seconds, UTC
  int offset = 0;      // seconds east of UTC
};

struct DashView {
  const Weather* weather;
  const DashSettings* settings;
  DashTime time;
  int battery = -1;
  bool linked = false;   // the iPhone is connected
  bool updating = false;
  bool asleep = false;   // drawn once before deep sleep
  bool hasBook = false;  // "Keep reading" is offered
  const char* problem = nullptr;  // why the last update failed
};

// Something that can be tapped. widget: kDashWeather, or an index for app widgets later.
constexpr int kDashWeather = -1;
struct DashCard {
  freeink::ui::Rect rect;
  int widget;
};

struct DashLayout {
  std::vector<DashCard> cards;
  freeink::ui::Rect header{}, apps{}, reading{};
};

// Draws the home screen and returns what can be tapped.
DashLayout drawDashboard(freeink::ui::DrawTarget& t, const DashView& v);

// Title and full text of the weather, for the reading view.
std::string dashDetail(const DashView& v, std::string& title);

}  // namespace companion
