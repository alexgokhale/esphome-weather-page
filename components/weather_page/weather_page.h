#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/core/color.h"
#include "esphome/core/component.h"
#include "esphome/core/static_task.h"
#include "esphome/components/display/display.h"

namespace esphome::weather_page {

struct Day {
  std::string weekday;
  int condition;
  int high;
  int low;
};

struct Weather {
  int condition;
  int temperature;
  int today_high;
  int today_low;
  std::vector<Day> days;
  bool rain_now;
  std::string rain_changes_at;
};

struct Pixel {
  int x;
  int y;
  Color color;
};
using Sprite = std::vector<Pixel>;

enum class DayLabels { LETTER, SHORT };
enum class UnderNow { HIGH_LOW, RAIN };

class WeatherPage : public PollingComponent {
 public:
  void setup() override;
  void update() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void draw();
  bool has_weather();

  void set_display(display::Display *display) { this->display_ = display; }
  void set_location(float latitude, float longitude);
  void set_day_labels(DayLabels labels) { this->day_labels_ = labels; }
  void set_under_now(UnderNow under) { this->under_now_ = under; }
  void set_divider(bool divider) { this->divider_ = divider; }

  void set_task_stack_in_psram(bool psram) { this->task_stack_in_psram_ = psram; }

 protected:
  static void fetch_task_(void *arg);
  void fetch_();
  std::string build_url_();
  void parse_(const std::string &body);

  Color temperature_color_(int temperature) const;
  std::string day_label_(const Day &day) const;
  Sprite high_low_sprite_(int high, int low, const char *high_prefix, const char *low_prefix) const;
  Sprite rain_sprite_(const Weather &weather) const;
  void day_column_(const std::string &label, const Day &day, float cx);
  void place_(const Sprite &sprite, int left, int top);
  void place_centred_(const Sprite &sprite, std::optional<float> cx, std::optional<float> cy, int left = 0,
                      int top = 0);

  display::Display *display_{nullptr};

  std::mutex settings_mutex_;
  std::optional<float> latitude_;
  std::optional<float> longitude_;

  DayLabels day_labels_{DayLabels::SHORT};
  UnderNow under_now_{UnderNow::HIGH_LOW};
  bool divider_{true};

  std::mutex weather_mutex_;
  std::optional<Weather> weather_;
  uint32_t last_success_ms_{0};

  StaticTask task_;
  bool task_stack_in_psram_{false};
};

}  // namespace esphome::weather_page
