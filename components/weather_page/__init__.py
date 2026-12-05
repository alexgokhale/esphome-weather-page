import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32, psram
from esphome.components.display import Display
from esphome.const import CONF_ID, CONF_DISPLAY_ID, CONF_LATITUDE, CONF_LONGITUDE
from esphome.const import CONF_TASK_STACK_IN_PSRAM

DEPENDENCIES = ["network", "display", "esp32"]
AUTO_LOAD = ["json"]

weather_page_ns = cg.esphome_ns.namespace("weather_page")
WeatherPage = weather_page_ns.class_("WeatherPage", cg.PollingComponent)
DayLabels = weather_page_ns.enum("DayLabels", is_class=True)
UnderNow = weather_page_ns.enum("UnderNow", is_class=True)

CONF_DAY_LABELS = "day_labels"
CONF_UNDER_NOW = "under_now"
CONF_DIVIDER = "divider"

DAY_LABELS = {"letter": DayLabels.LETTER, "short": DayLabels.SHORT}
UNDER_NOW = {"high_low": UnderNow.HIGH_LOW, "rain": UnderNow.RAIN}


CONFIG_SCHEMA = cv.All(
    cv.only_on_esp32,
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(WeatherPage),
            cv.Optional(CONF_TASK_STACK_IN_PSRAM): psram.validate_task_stack_in_psram,
            cv.GenerateID(CONF_DISPLAY_ID): cv.use_id(Display),
            cv.Required(CONF_LATITUDE): cv.float_range(min=-90, max=90),
            cv.Required(CONF_LONGITUDE): cv.float_range(min=-180, max=180),
            cv.Optional(CONF_DAY_LABELS, default="short"): cv.enum(DAY_LABELS, lower=True),
            cv.Optional(CONF_UNDER_NOW, default="high_low"): cv.enum(UNDER_NOW, lower=True),
            cv.Optional(CONF_DIVIDER, default=True): cv.boolean,
        }
    ).extend(cv.polling_component_schema("10min")),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    if config.get(CONF_TASK_STACK_IN_PSRAM):
        cg.add(var.set_task_stack_in_psram(True))
        psram.request_external_task_stack()

    cg.add(var.set_display(await cg.get_variable(config[CONF_DISPLAY_ID])))
    cg.add(var.set_location(config[CONF_LATITUDE], config[CONF_LONGITUDE]))
    cg.add(var.set_day_labels(config[CONF_DAY_LABELS]))
    cg.add(var.set_under_now(config[CONF_UNDER_NOW]))
    cg.add(var.set_divider(config[CONF_DIVIDER]))

    # Open-Meteo is reached over https
    esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_CERTIFICATE_BUNDLE", True)
    esp32.include_builtin_idf_component("esp_http_client")
    esp32.include_builtin_idf_component("esp-tls")
