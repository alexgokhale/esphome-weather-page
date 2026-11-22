# esphome-weather-page

An ESPHome component that shows the weather on a 128×32 LED dot matrix display.

![](docs/example.png)

## Usage

```yaml
external_components:
  - source: github://alexgokhale/esphome-weather-page
    components:
      - weather_page

display:
  - platform: hub75
    # ...
    pages:
      - id: weather_screen
        lambda: |-
          id(weather).draw();

weather_page:
  id: weather
  latitude: 51.5072
  longitude: -0.1276
```

| Setting               | Default    |                                                                     |
|-----------------------|------------|---------------------------------------------------------------------|
| `latitude`            | -          |                                                                     |
| `longitude`           | -          |                                                                     |
| `day_labels`          | `short`    | `short`: Mon, Tue. `letter`: M, T.                                  |
| `under_now`           | `high_low` | Under now: today's `high_low`, or `rain` for when rain starts/stops |
| `divider`             | `true`     |                                                                     |
| `update_interval`     | `10min`    |                                                                     |

If Open-Meteo can't be reached, the previously fetched forecast stays on the screen for up to 3 hours.
