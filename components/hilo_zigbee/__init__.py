"""Shows Home Assistant switches in Hilo, from one ESP32-C6."""
import esphome.codegen as cg
from esphome.components import esp32, switch
import esphome.config_validation as cv
from esphome.const import CONF_ENTITY_ID, CONF_ID
from esphome.core import CORE

DEPENDENCIES = ["esp32", "wifi", "api"]
AUTO_LOAD = ["switch"]

CONF_PAN_ID = "pan_id"
CONF_SWITCHES = "switches"

hilo_ns = cg.esphome_ns.namespace("hilo_zigbee")
HiloZigbee = hilo_ns.class_("HiloZigbee", cg.Component)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(HiloZigbee),
            cv.Optional(CONF_PAN_ID): cv.hex_uint16_t,
            # Key = switch number in Hilo, value = ESPHome switch
            cv.Required(CONF_SWITCHES): cv.Schema(
                {cv.int_range(min=1, max=25): cv.use_id(switch.Switch)}
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    esp32.only_on_variant(supported=[esp32.VARIANT_ESP32C6]),
)


def model_name(switch_id):
    """The name Hilo shows as the model: the entity ID, cut to Zigbee's 32 characters."""
    for conf in CORE.config.get("switch", []):
        if conf[CONF_ID].id == switch_id.id:
            name = str(conf.get(CONF_ENTITY_ID, switch_id.id))
            if len(name) > 32:
                name = name.split(".", 1)[-1]
            return name[:32]
    return switch_id.id[:32]


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if CONF_PAN_ID in config:
        cg.add(var.set_pan_id(config[CONF_PAN_ID]))
    for number, switch_id in config[CONF_SWITCHES].items():
        cg.add(var.set_switch(number - 1, await cg.get_variable(switch_id)))
        cg.add(var.set_model(number - 1, model_name(switch_id)))

    esp32.include_builtin_idf_component("ieee802154")
    esp32.request_software_coexistence()
    # Same radio settings as the Arduino version that Hilo accepted
    esp32.add_idf_sdkconfig_option("CONFIG_IEEE802154_ENABLED", True)
    esp32.add_idf_sdkconfig_option("CONFIG_IEEE802154_TIMING_OPTIMIZATION", True)
    # The default (-75) would hold back sends whenever Wi-Fi is heard nearby
    esp32.add_idf_sdkconfig_option("CONFIG_IEEE802154_CCA_THRESHOLD", -60)
