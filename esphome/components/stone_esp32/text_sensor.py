# text_sensor: platform: stone_esp32 -- the Thing's state on ESPHome's own
# page, so nobody has to open /stone to see whether it is connected.
#
#   text_sensor:
#     - platform: stone_esp32
#       status:
#         name: Stone Age
#       thing:
#         name: Thing
#       credential:
#         name: Credential from
import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_STATUS,
    ENTITY_CATEGORY_DIAGNOSTIC,
)

from . import StoneComponent, stone_esp32_ns

CONF_STONE_ESP32_ID = "stone_esp32_id"
CONF_THING = "thing"
# Not "platform", which names the platform of the text_sensor entry itself.
CONF_CREDENTIAL = "credential"

StoneTextSensors = stone_esp32_ns.class_("StoneTextSensors", cg.PollingComponent)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(StoneTextSensors),
            cv.GenerateID(CONF_STONE_ESP32_ID): cv.use_id(StoneComponent),
            # "Connected as M01", "Signing in to the platform", "Not set up:
            # open Stone Age settings", "Stopped: <why>".
            cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(
                icon="mdi:cloud-check-outline"
            ),
            # The code the Thing runs as.
            cv.Optional(CONF_THING): text_sensor.text_sensor_schema(
                icon="mdi:identifier",
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            ),
            # The platform's URL, or ".creds file".
            cv.Optional(CONF_CREDENTIAL): text_sensor.text_sensor_schema(
                icon="mdi:web",
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            ),
        }
    ).extend(cv.polling_component_schema("2s")),
    cv.has_at_least_one_key(CONF_STATUS, CONF_THING, CONF_CREDENTIAL),
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_STONE_ESP32_ID])
    var = cg.new_Pvariable(config[CONF_ID], parent)
    await cg.register_component(var, config)
    for key, setter in (
        (CONF_STATUS, "set_status"),
        (CONF_THING, "set_thing"),
        (CONF_CREDENTIAL, "set_credential"),
    ):
        if key in config:
            sens = await text_sensor.new_text_sensor(config[key])
            cg.add(getattr(var, setter)(sens))
