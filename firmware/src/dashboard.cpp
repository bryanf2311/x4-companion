#include "dashboard.h"

#include <ArduinoJson.h>
#include <Preferences.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "draw.h"
#include "text.h"
#include "weather_icons.h"

namespace companion {
namespace {

using freeink::ui::Color;
using freeink::ui::DrawTarget;
using freeink::ui::Paint;
using freeink::ui::Rect;
using freeink::ui::TextAlign;

Rect rc(int x, int y, int w, int h) { return freeink::ui::makeRect(x, y, w, h); }
Paint ink() { return Paint::solid(Color::Black); }

// Text the fonts can draw, cut to `cap` bytes on a whole character.
std::string clean(const char* s, size_t cap) {
  std::string out(cap + 1, '\0');
  copyDisplay(&out[0], s ? s : "", cap + 1);
  out.resize(strlen(out.c_str()));
  return out;
}

std::string urlEncode(const std::string& s) {
  static const char* k = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '.' || c == '_') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += k[c >> 4];
      out += k[c & 15];
    }
  }
  return out;
}

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && s[a] == ' ') ++a;
  while (b > a && s[b - 1] == ' ') --b;
  return s.substr(a, b - a);
}

bool startsCI(const char* s, const std::string& prefix) {
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (!s[i] || tolower(static_cast<unsigned char>(s[i])) != tolower(static_cast<unsigned char>(prefix[i]))) return false;
  }
  return true;
}

// ---------- dates ----------

const char* const kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char* const kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                               "July",    "August",   "September", "October", "November", "December"};

struct Day {
  int year = 0, month = 0, day = 0;
  bool ok() const { return year > 2000 && month >= 1 && month <= 12 && day >= 1 && day <= 31; }
};

Day parseDay(const std::string& s) {
  Day d;
  if (sscanf(s.c_str(), "%d-%d-%d", &d.year, &d.month, &d.day) != 3) d = Day{};
  return d;
}

int weekday(const Day& d) {  // Sakamoto; 0 = Sunday
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  const int y = d.month < 3 ? d.year - 1 : d.year;
  return (y + y / 4 - y / 100 + y / 400 + t[d.month - 1] + d.day) % 7;
}

Day localDay(int64_t utc, int offset) {
  const time_t t = static_cast<time_t>(utc + offset);
  struct tm tm{};
  gmtime_r(&t, &tm);
  return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday};
}

std::string isoDay(const Day& d) {
  char s[16];
  snprintf(s, sizeof s, "%04d-%02d-%02d", d.year, d.month, d.day);
  return s;
}

// Today if the clock is set, else the day of the weather that is shown.
Day shownDay(const DashView& v) {
  if (v.time.known) return localDay(v.time.now, v.time.offset);
  return v.weather->valid ? parseDay(v.weather->date) : Day{};
}

// ---------- drawing ----------

constexpr int kCardX = 20, kCardW = 440, kGap = 10, kWeatherH = 116, kHintH = 120;

void frame(DrawTarget& t, const Rect& r) { t.stroke(r, ink(), 2, 16); }

const uint8_t* weatherIcon(int code) {
  if (code == 0 || code == 1) return kWeatherSun;
  if (code == 2) return kWeatherCloudSun;
  if (code == 45 || code == 48) return kWeatherCloudFog;
  if (code >= 51 && code <= 57) return kWeatherCloudDrizzle;
  if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) return kWeatherCloudRain;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return kWeatherCloudSnow;
  if (code >= 95) return kWeatherCloudLightning;
  return kWeatherCloud;
}

void drawWeather(DrawTarget& t, const Rect& r, const Weather& w, const std::string& town) {
  frame(t, r);
  drawBits(t, r.x + 18, r.y + (r.height - kWeatherPx) / 2, kWeatherPx, kWeatherPx, weatherIcon(w.code));
  const int x = r.x + 102, width = r.right() - 16 - x;
  char temp[12], line[64];
  snprintf(temp, sizeof temp, "%d\xC2\xB0", w.temp);
  drawString(t, rc(x, r.y + 38, width, 44), temp, FontTitle);
  const int after = x + stringWidth(t, temp, FontTitle) + 14;
  drawString(t, rc(x, r.y + 9, width, 30), town.c_str(), FontSmall);
  drawString(t, rc(after, r.y + 40, r.right() - 16 - after, 40), weatherName(w.code), FontBody);
  snprintf(line, sizeof line, "High %d\xC2\xB0   Low %d\xC2\xB0   Rain %d%%", w.high, w.low, w.rain);
  drawString(t, rc(x, r.y + 79, width, 30), line, FontSmall);
}

// A card that explains how to fill the screen.
void drawHint(DrawTarget& t, const Rect& r, const char* title, const char* text) {
  frame(t, r);
  drawString(t, rc(r.x + 16, r.y + 12, r.width - 32, 34), title, FontBody);
  drawString(t, rc(r.x + 16, r.y + 50, r.width - 32, r.height - 58), text, FontSmall, TextAlign::Left, Color::Black,
             (r.height - 58) / 28);
}

}  // namespace

// ---------- settings ----------

DashSettings dashLoadSettings() {
  DashSettings s;
  Preferences p;
  if (p.begin("x4", true)) {
    s.town = p.getString("dtown", "").c_str();
    s.lat = p.getString("dlat", "").c_str();
    s.lon = p.getString("dlon", "").c_str();
    s.fahrenheit = p.getInt("dfahr", 1) != 0;
    s.sleepShowsDash = p.getInt("dsleep", 1) != 0;
    p.end();
  }
  return s;
}

void dashSaveSettings(const DashSettings& s) {
  Preferences p;
  if (!p.begin("x4", false)) return;
  p.putString("dtown", s.town.c_str());
  p.putString("dlat", s.lat.c_str());
  p.putString("dlon", s.lon.c_str());
  p.putInt("dfahr", s.fahrenheit);
  p.putInt("dsleep", s.sleepShowsDash);
  p.end();
}

// ---------- weather ----------

std::string weatherUrl(const DashSettings& s) {
  return "https://api.open-meteo.com/v1/forecast?latitude=" + urlEncode(s.lat) + "&longitude=" + urlEncode(s.lon) +
         "&current=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min,"
         "precipitation_probability_max&timezone=auto&forecast_days=1" +
         (s.fahrenheit ? "&temperature_unit=fahrenheit" : "");
}

bool parseWeather(const std::string& json, bool fahrenheit, Weather& out) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  JsonVariantConst now = doc["current"], day = doc["daily"];
  if (!now["temperature_2m"].is<float>() || !day["temperature_2m_max"][0].is<float>()) return false;
  Weather w;
  w.valid = true;
  w.fahrenheit = fahrenheit;
  w.date = clean(day["time"][0] | "", 10);
  w.temp = static_cast<int>(lroundf(now["temperature_2m"].as<float>()));
  w.code = now["weather_code"] | 0;
  w.high = static_cast<int>(lroundf(day["temperature_2m_max"][0].as<float>()));
  w.low = static_cast<int>(lroundf(day["temperature_2m_min"][0] | 0.0f));
  w.rain = day["precipitation_probability_max"][0] | 0;
  out = w;
  return true;
}

std::string geocodeUrl(const std::string& typed) {
  return "https://geocoding-api.open-meteo.com/v1/search?count=10&language=en&format=json&name=" +
         urlEncode(trim(typed.substr(0, typed.find(','))));
}

bool parseGeocode(const std::string& json, const std::string& typed, std::string& town, std::string& lat,
                  std::string& lon) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  JsonArrayConst found = doc["results"];
  if (found.size() == 0) return false;
  JsonObjectConst best = found[0];
  const size_t comma = typed.find(',');
  const std::string region = comma == std::string::npos ? "" : trim(typed.substr(comma + 1));
  if (!region.empty()) {
    for (JsonObjectConst r : found) {
      if (startsCI(r["admin1"] | "", region) || startsCI(r["country"] | "", region) ||
          startsCI(r["country_code"] | "", region)) {
        best = r;
        break;
      }
    }
  }
  if (!best["latitude"].is<float>() || !best["longitude"].is<float>()) return false;
  std::string name = best["name"] | "";
  const char* admin = best["admin1"] | "";
  if (*admin && name != admin) name += std::string(", ") + admin;
  town = clean(name.c_str(), 40);
  char num[16];
  snprintf(num, sizeof num, "%.2f", static_cast<double>(best["latitude"].as<float>()));
  lat = num;
  snprintf(num, sizeof num, "%.2f", static_cast<double>(best["longitude"].as<float>()));
  lon = num;
  return true;
}

const char* weatherName(int code) {
  if (code == 0) return "Clear";
  if (code == 1) return "Mostly clear";
  if (code == 2) return "Partly cloudy";
  if (code == 3) return "Cloudy";
  if (code == 45 || code == 48) return "Fog";
  if (code >= 51 && code <= 55) return "Drizzle";
  if (code == 56 || code == 57 || code == 66 || code == 67) return "Freezing rain";
  if (code >= 61 && code <= 65) return "Rain";
  if (code >= 80 && code <= 82) return "Showers";
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "Snow";
  if (code >= 95) return "Storms";
  return "Cloudy";
}

// ---------- screen ----------

DashLayout drawDashboard(DrawTarget& t, const DashView& v) {
  DashLayout out;
  const DashSettings& set = *v.settings;
  const Day day = shownDay(v);
  const char* status = v.updating ? "Updating..." : v.problem ? "Couldn't update" : "";

  // Date, battery, phone.
  if (day.ok()) {
    char num[4];
    snprintf(num, sizeof num, "%d", day.day);
    drawString(t, rc(20, 6, 172, 155), num, FontHuge);
    drawString(t, rc(204, 42, 256, 44), kDays[weekday(day)], FontTitle);
    drawString(t, rc(204, 86, 256, 34), kMonths[day.month - 1], FontBody);
    drawString(t, rc(204, 122, 256, 28), status, FontSmall);
  } else {
    drawString(t, rc(20, 46, 340, 48), "X4 Companion", FontTitle);
    drawString(t, rc(20, 100, 340, 28), status, FontSmall);
  }
  if (v.battery >= 0) {
    const Rect body = rc(418, 12, 38, 20);
    t.stroke(body, ink(), 2, 5);
    t.fill(rc(456, 18, 4, 8), ink());
    const int fill = 30 * (v.battery > 100 ? 100 : v.battery) / 100;
    if (fill > 0) t.fill(rc(body.x + 4, body.y + 4, fill, 12), ink());
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", v.battery);
    drawString(t, rc(338, 8, 72, 28), pct, FontSmall, TextAlign::Right);
  }
  if (v.linked) t.fill(rc(444, 56, 14, 14), ink(), 7);
  out.header = rc(0, 0, 480, 160);

  const int rule = day.ok() ? 164 : 144;
  t.fill(rc(20, rule, 440, 3), ink());

  // Weather card, or a card that says how to get one.
  int y = rule + 12;
  const bool weather = v.weather->valid && set.hasTown() && v.weather->fahrenheit == set.fahrenheit &&
                       (!v.time.known || v.weather->date == isoDay(day));
  if (weather) {
    const Rect r = rc(kCardX, y, kCardW, kWeatherH);
    out.cards.push_back({r, kDashWeather});
    drawWeather(t, r, *v.weather, set.town);
  } else if (!set.hasTown()) {
    drawHint(t, rc(kCardX, y, kCardW, kHintH), "Add your weather", "Set a town in Settings, Dashboard, or from the iPhone app.");
  } else {
    drawHint(t, rc(kCardX, y, kCardW, kHintH), "Weather",
             v.updating ? "Getting today's forecast..." : "Today's forecast appears after the next update.");
  }

  if (v.asleep) {
    t.fill(rc(20, 722, 440, 1), ink());
    drawString(t, rc(20, 732, 440, 40), "Asleep. Press the power button.", FontSmall, TextAlign::Center);
    return out;
  }
  out.apps = rc(20, 718, v.hasBook ? 215 : 440, 62);
  t.fill(out.apps, ink(), 16);
  drawString(t, out.apps, "Apps", FontBody, TextAlign::Center, Color::White);
  if (v.hasBook) {
    out.reading = rc(245, 718, 215, 62);
    t.stroke(out.reading, ink(), 2, 16);
    drawString(t, out.reading, "Keep reading", FontBody, TextAlign::Center);
  }
  return out;
}

std::string dashDetail(const DashView& v, std::string& title) {
  const Weather& w = *v.weather;
  title = "Weather";
  char s[200];
  snprintf(s, sizeof s,
           "Now %d\xC2\xB0, %s.\n\nHigh %d\xC2\xB0\nLow %d\xC2\xB0\nChance of rain %d%%\n\nForecast from open-meteo.com",
           w.temp, weatherName(w.code), w.high, w.low, w.rain);
  return v.settings->town + "\n\n" + s;
}

}  // namespace companion
