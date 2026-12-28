#include "dashboard.h"

#include <ArduinoJson.h>
#include <Preferences.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "crypto.h"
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
std::string clean(const char* s, size_t cap, bool newlines = false) {
  std::string out(cap + 1, '\0');
  copyDisplay(&out[0], s ? s : "", cap + 1, newlines);
  out.resize(strlen(out.c_str()));
  return out;
}

std::string hex(const uint8_t* d, size_t n) {
  static const char* k = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += k[d[i] >> 4];
    s += k[d[i] & 15];
  }
  return s;
}

void digest(const std::string& text, uint8_t out[32]) {
  Sha256 sha;
  sha.update(text.data(), text.size());
  sha.finish(out);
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

struct Moment {
  Day date;
  int hour, minute;
};

Moment local(int64_t utc, int offset) {
  const time_t t = static_cast<time_t>(utc + offset);
  struct tm tm{};
  gmtime_r(&t, &tm);
  return {{tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday}, tm.tm_hour, tm.tm_min};
}

std::string isoDay(const Day& d) {
  char s[16];
  snprintf(s, sizeof s, "%04d-%02d-%02d", d.year, d.month, d.day);
  return s;
}

// The day the screen is about: today if the clock is set, else the newest data's day.
Day shownDay(const DashView& v) {
  if (v.time.known) return local(v.time.now, v.time.offset).date;
  const std::string brief = v.brief->valid ? v.brief->date : "";
  const std::string weather = v.weather->valid ? v.weather->date : "";
  return parseDay(brief > weather ? brief : weather);
}

std::string updatedLine(const DashView& v) {
  if (v.updating) return "Updating...";
  if (v.problem) return "Couldn't update";
  const Brief& b = *v.brief;
  if (!b.valid) return "";
  const Day written = parseDay(b.date);
  char s[40];
  if (written.ok() && isoDay(shownDay(v)) != b.date) {
    snprintf(s, sizeof s, "From %.3s %d", kMonths[written.month - 1], written.day);
  } else if (v.time.known && b.generated > 0) {
    const Moment m = local(b.generated, v.time.offset);
    snprintf(s, sizeof s, "Updated %d:%02d %s", m.hour % 12 ? m.hour % 12 : 12, m.minute, m.hour < 12 ? "AM" : "PM");
  } else {
    s[0] = '\0';
  }
  return s;
}

// ---------- drawing ----------

// How many lines `s` needs in `width`, wrapping at spaces.
int lineCount(DrawTarget& t, const std::string& s, freeink::ui::FontId font, int width, int cap) {
  int lines = 1;
  std::string line, word;
  const auto place = [&] {
    if (word.empty()) return;
    const std::string joined = line.empty() ? word : line + " " + word;
    if (!line.empty() && stringWidth(t, joined.c_str(), font) > width) {
      ++lines;
      line = word;
    } else {
      line = joined;
    }
    word.clear();
  };
  for (char c : s) {
    if (c == ' ') place();
    else word += c;
  }
  place();
  return lines < cap ? lines : cap;
}

constexpr int kCardX = 20, kCardW = 440, kRowH = 34, kTextH = 28;
constexpr int kTop = 248, kBottom = 700, kGap = 10, kWeatherH = 116, kStatH = 120;

int cardHeight(DrawTarget& t, const DashWidget& w) {
  switch (w.type) {
    case DashWidget::Type::List: return 56 + kRowH * static_cast<int>(w.rows.empty() ? 1 : w.rows.size());
    case DashWidget::Type::Text: return 56 + kTextH * lineCount(t, w.text, FontSmall, kCardW - 32, 5);
    case DashWidget::Type::Stat: return kStatH;
  }
  return kStatH;
}

void frame(DrawTarget& t, const Rect& r) { t.stroke(r, ink(), 2, 16); }

void cardTitle(DrawTarget& t, const Rect& r, const std::string& title, const char* right) {
  drawString(t, rc(r.x + 16, r.y + 9, r.width - 32, 30), title.c_str(), FontSmall);
  if (right && *right) drawString(t, rc(r.x + 16, r.y + 9, r.width - 32, 30), right, FontSmall, TextAlign::Right);
  t.fill(rc(r.x + 16, r.y + 41, r.width - 32, 1), ink());
}

void drawWidget(DrawTarget& t, const Rect& r, const DashWidget& w) {
  frame(t, r);
  if (w.type == DashWidget::Type::Stat) {
    drawString(t, rc(r.x + 16, r.y + 9, r.width - 32, 30), w.title.c_str(), FontSmall);
    drawString(t, rc(r.x + 16, r.y + 40, r.width - 32, 44), w.value.c_str(), FontTitle);
    drawString(t, rc(r.x + 16, r.y + 82, r.width - 32, 30), w.text.c_str(), FontSmall);
    return;
  }
  char more[24] = {};
  if (w.more > 0) snprintf(more, sizeof more, "+%d more", w.more);
  cardTitle(t, r, w.title, more);
  if (w.type == DashWidget::Type::Text) {
    const int lines = (r.height - 56) / kTextH;
    drawString(t, rc(r.x + 16, r.y + 47, r.width - 32, kTextH * lines), w.text.c_str(), FontSmall, TextAlign::Left,
               Color::Black, lines);
    return;
  }
  int y = r.y + 47;
  if (w.rows.empty()) drawString(t, rc(r.x + 16, y, r.width - 32, kRowH), "Nothing today", FontSmall);
  bool labels = false;
  for (const auto& row : w.rows) labels = labels || !row.label.empty();
  for (const auto& row : w.rows) {
    int x = r.x + 16;
    if (w.check) {
      t.stroke(rc(x + 2, y + 8, 18, 18), ink(), 2, 4);
      x += 32;
    } else if (labels) {
      drawString(t, rc(x, y, 108, kRowH), row.label.c_str(), FontSmall);
      x += 114;
    }
    drawString(t, rc(x, y, r.right() - 16 - x, kRowH), row.text.c_str(), FontSmall);
    y += kRowH;
  }
}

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
             (r.height - 58) / kTextH);
}

}  // namespace

// ---------- settings ----------

DashSettings dashLoadSettings() {
  DashSettings s;
  Preferences p;
  if (p.begin("x4", true)) {
    s.code = p.getString("dcode", "").c_str();
    s.town = p.getString("dtown", "").c_str();
    s.lat = p.getString("dlat", "").c_str();
    s.lon = p.getString("dlon", "").c_str();
    s.fahrenheit = p.getInt("dfahr", 1) != 0;
    s.morning = p.getInt("dmorning", s.morning);
    s.sleepShowsDash = p.getInt("dsleep", 1) != 0;
    p.end();
  }
  return s;
}

void dashSaveSettings(const DashSettings& s) {
  Preferences p;
  if (!p.begin("x4", false)) return;
  p.putString("dcode", s.code.c_str());
  p.putString("dtown", s.town.c_str());
  p.putString("dlat", s.lat.c_str());
  p.putString("dlon", s.lon.c_str());
  p.putInt("dfahr", s.fahrenheit);
  p.putInt("dmorning", s.morning);
  p.putInt("dsleep", s.sleepShowsDash);
  p.end();
}

// ---------- brief ----------

std::string normalizeCode(const std::string& text) {
  std::string out;
  for (unsigned char c : text) {
    if (c == ' ' || c == '-') continue;
    if (!isalpha(c)) return "";
    out += static_cast<char>(tolower(c));
  }
  return out.size() == 20 ? out : "";
}

std::string briefPath(const std::string& code, int morning) {
  uint8_t id[32];
  digest("x4-brief-id:" + code, id);
  char at[16];
  snprintf(at, sizeof at, "?at=%02d%02d", morning / 60, morning % 60);
  return "/brief/" + hex(id, 16) + at;
}

// "X4B1", a 12-byte nonce, then AES-256-GCM ciphertext with its 16-byte tag.
bool openBrief(const std::string& blob, const std::string& code, Brief& out, std::string& why) {
  if (blob.size() < 4 + 12 + 16 || blob.size() > kMaxBriefBytes || blob.compare(0, 4, "X4B1") != 0) {
    why = "The brief on the server is damaged";
    return false;
  }
  uint8_t key[32];
  digest("x4-brief-key:" + code, key);
  const auto* p = reinterpret_cast<const uint8_t*>(blob.data());
  const size_t n = blob.size() - 4 - 12 - 16;
  std::string json(n, '\0');
  if (!aesGcmOpen(key, p + 4, p, 4, p + 16, n, p + 16 + n, reinterpret_cast<uint8_t*>(&json[0]))) {
    why = "The brief code does not match";
    return false;
  }
  if (!parseBrief(json, out)) {
    why = "The brief on the server is damaged";
    return false;
  }
  return true;
}

bool parseBrief(const std::string& json, Brief& out) {
  JsonDocument doc;
  if (deserializeJson(doc, json) || (doc["v"] | 0) != 1) return false;
  Brief b;
  b.valid = true;
  b.generated = doc["generated"] | static_cast<int64_t>(0);
  b.date = clean(doc["date"] | "", 10);
  b.headline = clean(doc["headline"] | "", 120);
  for (JsonObjectConst w : doc["widgets"].as<JsonArrayConst>()) {
    if (b.widgets.size() >= 8) break;
    const char* type = w["type"] | "";
    DashWidget out_;
    if (!strcmp(type, "list")) out_.type = DashWidget::Type::List;
    else if (!strcmp(type, "stat")) out_.type = DashWidget::Type::Stat;
    else if (!strcmp(type, "text")) out_.type = DashWidget::Type::Text;
    else continue;
    out_.title = clean(w["title"] | "", 24);
    out_.value = clean(w["value"] | "", 12);
    out_.text = clean(w["text"] | "", 400);
    out_.detail = clean(w["detail"] | "", 4000, true);
    out_.check = w["check"] | false;
    out_.more = w["more"] | 0;
    for (JsonObjectConst r : w["rows"].as<JsonArrayConst>()) {
      if (out_.rows.size() >= 5) break;
      out_.rows.push_back({clean(r["l"] | "", 12), clean(r["t"] | "", 80)});
    }
    b.widgets.push_back(std::move(out_));
  }
  out = std::move(b);
  return true;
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

DashLayout drawDashboard(DrawTarget& t, const DashView& v, int page) {
  DashLayout out;
  const Brief& brief = *v.brief;
  const DashSettings& set = *v.settings;
  const Day day = shownDay(v);

  // Date, battery, phone.
  const std::string updated = updatedLine(v);
  if (day.ok()) {
    char num[4];
    snprintf(num, sizeof num, "%d", day.day);
    drawString(t, rc(20, 6, 172, 155), num, FontHuge);
    drawString(t, rc(204, 42, 200, 44), kDays[weekday(day)], FontTitle);
    drawString(t, rc(204, 86, 256, 34), kMonths[day.month - 1], FontBody);
    drawString(t, rc(204, 122, 256, 28), updated.c_str(), FontSmall);
  } else {
    drawString(t, rc(20, 46, 340, 48), "X4 Companion", FontTitle);
    drawString(t, rc(20, 100, 340, 28), updated.c_str(), FontSmall);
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
  if (v.linked) t.fill(rc(444, 56, 14, 14), ink(), 7);  // the iPhone is connected
  out.header = rc(0, 0, 480, 160);

  // Headline, only while it is about the day on screen.
  const bool current = brief.valid && isoDay(day) == brief.date;
  const bool headline = current && !brief.headline.empty();
  if (headline) {
    drawString(t, rc(20, 162, 440, 68), brief.headline.c_str(), FontBody, TextAlign::Left, Color::Black, 2);
  }
  const int rule = headline ? 236 : day.ok() ? 164 : 144;
  t.fill(rc(20, rule, 440, 3), ink());

  // Cards, packed into pages in order: weather first, then the brief's widgets.
  const bool weather = v.weather->valid && set.hasTown() && v.weather->fahrenheit == set.fahrenheit &&
                       (!v.time.known || v.weather->date >= isoDay(day));
  struct Placed {
    DashCard card;
    int page;
  };
  std::vector<Placed> placed;
  const int top = rule + 12;
  int y = top, at = 0;
  bool half = false;  // a stat card is waiting for a neighbour on its right
  const auto put = [&](int widget, int h, bool stat) {
    if (stat && half) {
      half = false;
      placed.push_back({{rc(245, y - kStatH - kGap, 215, kStatH), widget}, at});
      return;
    }
    if (y + h > kBottom && y > top) {
      y = top;
      ++at;
    }
    half = stat;
    placed.push_back({{rc(kCardX, y, stat ? 215 : kCardW, h), widget}, at});
    y += h + kGap;
  };
  if (weather) put(kDashWeather, kWeatherH, false);
  for (size_t i = 0; i < brief.widgets.size(); ++i) {
    const DashWidget& w = brief.widgets[i];
    put(static_cast<int>(i), cardHeight(t, w), w.type == DashWidget::Type::Stat);
  }
  const int pages = placed.empty() ? 1 : placed.back().page + 1;
  out.pages = pages < kDashMaxPages ? pages : kDashMaxPages;
  out.page = page < 0 ? 0 : page >= out.pages ? out.pages - 1 : page;
  for (const Placed& p : placed) {
    if (p.page != out.page) continue;
    out.cards.push_back(p.card);
    if (p.card.widget == kDashWeather) drawWeather(t, p.card.rect, *v.weather, set.town);
    else drawWidget(t, p.card.rect, brief.widgets[p.card.widget]);
  }

  // What is still missing, in the space the cards left.
  if (out.page == out.pages - 1) {
    const auto hint = [&](const char* title, const char* text) {
      if (y + 120 > kBottom) return;
      drawHint(t, rc(kCardX, y, kCardW, 120), title, text);
      y += 120 + kGap;
    };
    if (set.code.empty() && !brief.valid) {
      hint("Add your morning brief", "In the iPhone app, open Dashboard and enter your brief code.");
    } else if (!brief.valid) {
      hint("No brief yet", v.problem ? v.problem : "It appears here after the next update.");
    }
    if (!set.hasTown()) {
      hint("Add your weather", "Set a town in Settings, Dashboard, or from the iPhone app.");
    } else if (!weather) {
      hint("Weather", v.updating ? "Getting today's forecast..." : "Today's forecast appears after the next update.");
    }
  }

  if (out.pages > 1) {
    const int width = out.pages * 18 - 10;
    for (int i = 0; i < out.pages; ++i) {
      const Rect dot = rc(240 - width / 2 + i * 18, 704, 8, 8);
      if (i == out.page) t.fill(dot, ink(), 4);
      else t.stroke(dot, ink(), 2, 4);
    }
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

std::string dashDetail(const DashView& v, int widget, std::string& title) {
  std::string text;
  if (widget == kDashWeather) {
    const Weather& w = *v.weather;
    title = "Weather";
    char s[200];
    snprintf(s, sizeof s,
             "Now %d\xC2\xB0, %s.\n\nHigh %d\xC2\xB0\nLow %d\xC2\xB0\nChance of rain %d%%\n\nForecast from open-meteo.com",
             w.temp, weatherName(w.code), w.high, w.low, w.rain);
    return v.settings->town + "\n\n" + s;
  }
  if (widget < 0 || widget >= static_cast<int>(v.brief->widgets.size())) return text;
  const DashWidget& w = v.brief->widgets[widget];
  title = w.title;
  if (!w.detail.empty()) return w.detail;
  if (w.type == DashWidget::Type::Stat) return w.value + "\n" + w.text;
  if (w.type == DashWidget::Type::Text) return w.text;
  for (const auto& r : w.rows) {
    text += w.check ? "\xC2\xB7 " : r.label.empty() ? "" : r.label + "  ";
    text += r.text + "\n\n";
  }
  if (w.more > 0) text += "+" + std::to_string(w.more) + " more";
  return text.empty() ? "Nothing today" : text;
}

}  // namespace companion
