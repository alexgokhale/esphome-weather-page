#include "weather_page.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"

#include "esphome/components/json/json_util.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "assets.h"

namespace esphome::weather_page {

static const char *const TAG = "weather_page";

static const Color WHITE = Color(0xFFFFFF);
static const Color GREY = Color(0xA7A7A7);
static const Color LOW = Color(0x7A7A7A);
static const Color BLUE = Color(0x5096FF);
static const Color DIVIDER = Color(0x262626);

static const int WIDTH = 128;
static const int LABEL_TOP = 1;
static const int TEMP_TOP = 24;
static const float NOW_MIDDLE = 8.5f;
static const int NOW_ICON_SLOT = 16;
static const int NOW_TEMP_SLOT = 19;

static const uint32_t STALE_AFTER_MS = 3 * 60 * 60 * 1000;
static const size_t MAX_RESPONSE_BYTES = 6 * 1024;

static const int RAIN_CHANCE_THRESHOLD = 40;
static const int RAIN_HOURS = 12;
static const float WINDY_KMH = 39.0f;

static int round_half_up(float value) { return static_cast<int>(std::floor(value + 0.5f)); }

struct Box {
  int x0, x1, y0, y1;
};

static Box ink(const Sprite &sprite) {
  if (sprite.empty()) {
    return {0, -1, 0, -1};
  }
  Box box{sprite[0].x, sprite[0].x, sprite[0].y, sprite[0].y};
  for (const auto &p : sprite) {
    box.x0 = std::min(box.x0, p.x);
    box.x1 = std::max(box.x1, p.x);
    box.y0 = std::min(box.y0, p.y);
    box.y1 = std::max(box.y1, p.y);
  }
  return box;
}

static int ink_width(const Sprite &sprite) {
  Box box = ink(sprite);
  return box.x1 - box.x0 + 1;
}

static void append(Sprite &out, const Sprite &sprite, int left, int top) {
  Box box = ink(sprite);
  for (const auto &p : sprite) {
    out.push_back({p.x - box.x0 + left, p.y - box.y0 + top, p.color});
  }
}

static const assets::Glyph *find_glyph(uint32_t code, bool big) {
  if (big) {
    if (code == '-') return &assets::BIG_FONT[0];
    if (code >= '0' && code <= '9') return &assets::BIG_FONT[1 + code - '0'];
    return nullptr;
  }
  if (code == 0xB0) return &assets::SMALL_FONT[assets::SMALL_DEGREE_INDEX];
  if (code >= 32 && code <= 126) return &assets::SMALL_FONT[code - 32];
  return &assets::SMALL_FONT['?' - 32];
}

static Sprite text_sprite(const std::string &text, Color color, bool big = false) {
  Sprite out;
  int x = 0;
  int y = big ? -assets::BIG_TOP : 0;
  for (size_t i = 0; i < text.size(); i++) {
    uint32_t code = static_cast<uint8_t>(text[i]);
    // The only non-ASCII character used is the degree sign, 0xC2 0xB0 in UTF-8
    if (code == 0xC2 && i + 1 < text.size()) {
      code = static_cast<uint8_t>(text[++i]);
    }
    const assets::Glyph *glyph = find_glyph(code, big);
    if (glyph == nullptr) continue;
    // top is -1 for glyphs that reach above the capitals, like "&"
    for (int row = 0; row < glyph->rows; row++) {
      uint16_t bits = glyph->bits[row];
      for (int col = 0; col < 16; col++) {
        if (bits & (1 << (15 - col))) out.push_back({x + col, y + glyph->top + row, color});
      }
    }
    x += glyph->advance;
  }
  return out;
}

static Sprite icon_sprite(int condition, bool big) {
  const assets::Icon &icon = (big ? assets::BIG_ICONS : assets::MEDIUM_ICONS)[condition];
  Sprite out;
  out.reserve(icon.count);
  for (int i = 0; i < icon.count; i++) {
    out.push_back({icon.pixels[i].x, icon.pixels[i].y, Color(icon.pixels[i].color)});
  }
  return out;
}

static Sprite big_temp_sprite(int temperature, Color color) {
  Sprite digits = text_sprite(to_string(temperature), color, true);
  Sprite degree = text_sprite("\xC2\xB0", color);
  Sprite out;
  append(out, digits, 0, 0);
  append(out, degree, ink_width(digits) + 1, 0);
  return out;
}

static int condition_index(const char *name) {
  for (int i = 0; i < assets::CONDITION_COUNT; i++) {
    if (strcmp(name, assets::CONDITION_NAMES[i]) == 0) return i;
  }
  return assets::CLOUDY;
}

// Maps a WMO weather code from Open-Meteo to Home Assistant's condition names
static const char *wmo_condition(int code, bool is_day) {
  if (code == 0) return is_day ? "sunny" : "clear-night";
  if (code <= 2) return is_day ? "partlycloudy" : "partlycloudy-night";
  if (code == 3) return "cloudy";
  if (code == 45 || code == 48) return "fog";
  if (code == 56 || code == 57 || code == 66 || code == 67) return "snowy-rainy";
  if (code == 65 || code == 82) return "pouring";
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "snowy";
  if (code == 96 || code == 99) return "hail";
  if (code == 95) return "lightning-rainy";
  return "rainy";
}

// Clear or cloudy skies with a strong wind show as windy instead
static const char *with_wind(const char *condition, float wind_kmh) {
  if (wind_kmh < WINDY_KMH) return condition;
  if (strcmp(condition, "cloudy") == 0) return "windy-variant";
  if (strncmp(condition, "sunny", 5) == 0 || strncmp(condition, "clear", 5) == 0 ||
      strncmp(condition, "partly", 6) == 0) {
    return "windy";
  }
  return condition;
}

// "2026-11-22" to "Sun"
static std::string weekday(const char *date) {
  static const char *const NAMES[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  int y, m, d;
  if (date == nullptr || sscanf(date, "%d-%d-%d", &y, &m, &d) != 3) return "";
  // Sakamoto's method
  static const int OFFSETS[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y -= 1;
  return NAMES[(y + y / 4 - y / 100 + y / 400 + OFFSETS[(m - 1) % 12] + d) % 7];
}

static std::vector<float> spread(const std::vector<int> &widths, int left, int right) {
  std::vector<float> centres;
  int n = widths.size();
  if (n == 0) return centres;
  float slot = (right - left + 1) / static_cast<float>(n);
  bool fits = std::all_of(widths.begin(), widths.end(), [slot](int w) { return w <= slot - 5; });
  if (fits || n == 1) {
    for (int i = 0; i < n; i++) centres.push_back(left + slot * i + (slot - 1) / 2);
    return centres;
  }
  int total = 0;
  for (int w : widths) total += w;
  float gap = (right - left + 1 - total) / static_cast<float>(n - 1);
  float x = left;
  for (int w : widths) {
    centres.push_back(x + (w - 1) / 2.0f);
    x += w + gap;
  }
  return centres;
}

void WeatherPage::setup() {
  if (!this->task_.create(&WeatherPage::fetch_task_, "weather_page", 12288, this, 1, this->task_stack_in_psram_)) {
    ESP_LOGE(TAG, "Couldn't start the fetch task");
    this->mark_failed();
    return;
  }
  this->set_timeout("first_fetch", 15000, [this]() { this->update(); });
}

void WeatherPage::update() {
  // Wake the fetch task
  if (this->task_.is_created()) {
    xTaskNotifyGive(this->task_.get_handle());
  }
}

void WeatherPage::dump_config() {
  std::lock_guard<std::mutex> lock(this->settings_mutex_);
  ESP_LOGCONFIG(TAG, "Weather Page:");
  if (this->latitude_.has_value() && this->longitude_.has_value()) {
    ESP_LOGCONFIG(TAG, "  Location: %.4f, %.4f", *this->latitude_, *this->longitude_);
  }
  LOG_UPDATE_INTERVAL(this);
}

bool WeatherPage::has_weather() {
  std::lock_guard<std::mutex> lock(this->weather_mutex_);
  if (this->weather_.has_value() && millis() - this->last_success_ms_ > STALE_AFTER_MS) {
    this->weather_.reset();
  }
  return this->weather_.has_value();
}

void WeatherPage::set_location(float latitude, float longitude) {
  std::lock_guard<std::mutex> lock(this->settings_mutex_);
  this->latitude_ = latitude;
  this->longitude_ = longitude;
}

void WeatherPage::fetch_task_(void *arg) {
  auto *self = static_cast<WeatherPage *>(arg);
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->fetch_();
  }
}

std::string WeatherPage::build_url_() {
  std::lock_guard<std::mutex> lock(this->settings_mutex_);
  if (!this->latitude_.has_value() || !this->longitude_.has_value()) {
    return "";
  }
  // Times come back in the location's own timezone because of timezone=auto
  return str_sprintf("https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&timezone=auto"
                     "&forecast_days=4&forecast_hours=%d"
                     "&current=temperature_2m,weather_code,is_day,wind_speed_10m"
                     "&hourly=precipitation_probability"
                     "&daily=weather_code,temperature_2m_max,temperature_2m_min",
                     *this->latitude_, *this->longitude_, RAIN_HOURS);
}

void WeatherPage::fetch_() {
  std::string url = this->build_url_();
  if (url.empty()) {
    ESP_LOGV(TAG, "Location not set; skipping");
    return;
  }

  ESP_LOGD(TAG, "Fetching the forecast");
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.timeout_ms = 10000;
  config.crt_bundle_attach = esp_crt_bundle_attach;

  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (client == nullptr) {
    ESP_LOGW(TAG, "Couldn't create HTTP client");
    return;
  }

  std::string body;
  esp_err_t err = esp_http_client_open(client, 0);
  if (err == ESP_OK) {
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status == 200) {
      char buffer[512];
      int read;
      while ((read = esp_http_client_read(client, buffer, sizeof(buffer))) > 0) {
        if (body.size() + read > MAX_RESPONSE_BYTES) {
          ESP_LOGW(TAG, "Response too large, skipping");
          body.clear();
          break;
        }
        body.append(buffer, read);
      }
    } else {
      ESP_LOGW(TAG, "Open-Meteo returned HTTP %d", status);
    }
  } else {
    ESP_LOGW(TAG, "Request failed: %s", esp_err_to_name(err));
  }
  esp_http_client_close(client);
  esp_http_client_cleanup(client);

  if (!body.empty()) {
    this->parse_(body);
  }
}

void WeatherPage::parse_(const std::string &body) {
  Weather weather;

  bool valid = json::parse_json(body, [&weather](JsonObject root) -> bool {
    JsonObject current = root["current"];
    JsonArray rain = root["hourly"]["precipitation_probability"];
    JsonArray hours = root["hourly"]["time"];
    JsonArray dates = root["daily"]["time"];
    JsonArray codes = root["daily"]["weather_code"];
    JsonArray highs = root["daily"]["temperature_2m_max"];
    JsonArray lows = root["daily"]["temperature_2m_min"];
    if (current.isNull() || dates.size() < 1 || codes.size() < dates.size() || highs.size() < dates.size() ||
        lows.size() < dates.size()) {
      return false;
    }

    const char *now = wmo_condition(current["weather_code"] | 3, (current["is_day"] | 1) == 1);
    weather.condition = condition_index(with_wind(now, current["wind_speed_10m"] | 0.0f));
    weather.temperature = round_half_up(current["temperature_2m"] | 0.0f);
    weather.today_high = round_half_up(highs[0] | 0.0f);
    weather.today_low = round_half_up(lows[0] | 0.0f);

    for (size_t i = 1; i < dates.size() && weather.days.size() < 3; i++) {
      weather.days.push_back({weekday(dates[i] | (const char *) nullptr),
                              condition_index(wmo_condition(codes[i] | 3, true)), round_half_up(highs[i] | 0.0f),
                              round_half_up(lows[i] | 0.0f)});
    }

    bool first_wet = false;
    weather.rain_now = false;
    for (size_t i = 0; i < rain.size() && i < static_cast<size_t>(RAIN_HOURS); i++) {
      bool wet = (rain[i] | 0) >= RAIN_CHANCE_THRESHOLD;
      if (i == 0) {
        first_wet = wet;
        weather.rain_now = wet;
      } else if (wet != first_wet) {
        // "2026-11-21T16:00" to "16"
        const char *time = hours[i] | "";
        if (strlen(time) >= 13) weather.rain_changes_at = std::string(time + 11, 2);
        break;
      }
    }
    return true;
  });

  if (!valid) {
    ESP_LOGW(TAG, "Couldn't parse Open-Meteo's response");
    return;
  }

  ESP_LOGD(TAG, "Now %s %d, today %d/%d, %u days, rain %s until %s", assets::CONDITION_NAMES[weather.condition],
           weather.temperature, weather.today_high, weather.today_low, (unsigned) weather.days.size(),
           weather.rain_now ? "now" : "not now", weather.rain_changes_at.empty() ? "-" : weather.rain_changes_at.c_str());
  std::lock_guard<std::mutex> lock(this->weather_mutex_);
  this->weather_ = weather;
  this->last_success_ms_ = millis();
}

Color WeatherPage::temperature_color_(int t) const {
  if (t <= 0) return Color(0x9BC3FF);
  if (t <= 8) return Color(0xC8DCFF);
  if (t <= 16) return WHITE;
  if (t <= 22) return Color(0xFFE08A);
  if (t <= 27) return Color(0xFFB347);
  return Color(0xFF7A45);
}

std::string WeatherPage::day_label_(const Day &day) const {
  if (this->day_labels_ == DayLabels::LETTER) return day.weekday.substr(0, 1);
  return day.weekday;
}

Sprite WeatherPage::high_low_sprite_(int high, int low, const char *high_prefix, const char *low_prefix) const {
  Sprite hi = text_sprite(high_prefix + to_string(high), this->temperature_color_(high));
  Sprite lo = text_sprite(low_prefix + to_string(low), LOW);
  Sprite out;
  append(out, hi, 0, 0);
  append(out, lo, ink_width(hi) + 3, 0);
  return out;
}

Sprite WeatherPage::rain_sprite_(const Weather &weather) const {
  const std::string &change = weather.rain_changes_at;
  if (!weather.rain_now && change.empty()) return text_sprite("Dry", GREY);

  std::string label = weather.rain_now ? (change.empty() ? "all day" : "til " + change) : change + ":00";
  Sprite text = text_sprite(label, BLUE);
  Box box = ink(text);
  Sprite out;
  append(out, text, 5, 0);
  int top = box.y1 - box.y0 - 4;
  static const int DROP[][2] = {{1, 0}, {1, 1}, {0, 2}, {1, 2}, {2, 2}, {0, 3}, {1, 3}, {2, 3}, {1, 4}};
  for (const auto &p : DROP) out.push_back({p[0], top + p[1], BLUE});
  return out;
}

void WeatherPage::place_(const Sprite &sprite, int left, int top) {
  Box box = ink(sprite);
  for (const auto &p : sprite) {
    this->display_->draw_pixel_at(p.x - box.x0 + left, p.y - box.y0 + top, p.color);
  }
}

void WeatherPage::place_centred_(const Sprite &sprite, std::optional<float> cx, std::optional<float> cy, int left,
                                 int top) {
  Box box = ink(sprite);
  int x = cx.has_value() ? round_half_up(*cx - (box.x1 - box.x0) / 2.0f) : left;
  int y = cy.has_value() ? round_half_up(*cy - (box.y1 - box.y0) / 2.0f) : top;
  this->place_(sprite, x, y);
}

void WeatherPage::day_column_(const std::string &label, const Day &day, float cx) {
  static const float icon_middle = [] {
    Box box = ink(text_sprite("M", GREY));
    return (LABEL_TOP + box.y1 - box.y0 + TEMP_TOP) / 2.0f;
  }();
  this->place_centred_(text_sprite(label, GREY), cx, {}, 0, LABEL_TOP);
  this->place_centred_(icon_sprite(day.condition, false), cx, icon_middle);
  this->place_centred_(this->high_low_sprite_(day.high, day.low, "", ""), cx, {}, 0, TEMP_TOP);
}

void WeatherPage::draw() {
  std::optional<Weather> current;
  if (this->has_weather()) {
    std::lock_guard<std::mutex> lock(this->weather_mutex_);
    current = this->weather_;
  }
  if (!current.has_value()) {
    this->place_centred_(text_sprite("No weather yet", GREY), WIDTH / 2.0f, 15.5f);
    return;
  }
  const Weather &w = *current;

  Sprite now_icon = icon_sprite(w.condition, true);
  Sprite temp = big_temp_sprite(w.temperature, this->temperature_color_(w.temperature));
  this->place_centred_(now_icon, (NOW_ICON_SLOT - 1) / 2.0f, NOW_MIDDLE);
  int temp_left = NOW_ICON_SLOT + 3;
  int temp_width = std::max(NOW_TEMP_SLOT, ink_width(temp));
  this->place_centred_(temp, temp_left + (temp_width - 1) / 2.0f, NOW_MIDDLE);
  int right = temp_left + temp_width - 1;
  Sprite under = this->under_now_ == UnderNow::HIGH_LOW ? this->high_low_sprite_(w.today_high, w.today_low, "H", "L")
                                                        : this->rain_sprite_(w);
  this->place_centred_(under, right / 2.0f, {}, 0, TEMP_TOP);

  int now_right = std::max(right, ink_width(under) - 1);
  int days_left = now_right + 5;
  if (this->divider_) {
    for (int y = 2; y < 30; y++) this->display_->draw_pixel_at(now_right + 4, y, DIVIDER);
    days_left = now_right + 7;
  }

  std::vector<int> widths;
  for (const auto &day : w.days) {
    widths.push_back(std::max({ink_width(text_sprite(this->day_label_(day), GREY)),
                               ink_width(icon_sprite(day.condition, false)),
                               ink_width(this->high_low_sprite_(day.high, day.low, "", ""))}));
  }
  std::vector<float> centres = spread(widths, days_left, WIDTH - 1);
  for (size_t i = 0; i < w.days.size(); i++) {
    this->day_column_(this->day_label_(w.days[i]), w.days[i], centres[i]);
  }
}

}  // namespace esphome::weather_page
