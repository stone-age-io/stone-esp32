# stone_esp32 for ESPHome: an ESPHome device as a Thing on the Stone Age
# platform. This file only checks the YAML and generates the C++. The work is
# the library's, include/stone_esp32.h at the root of this repo.
from pathlib import Path

import esphome.codegen as cg
from esphome.components.esp32 import add_idf_component, require_certificate_bundle
import esphome.config_validation as cv
from esphome.const import CONF_ID

CODEOWNERS = []
DEPENDENCIES = ["network"]

CONF_CODE = "code"
CONF_PREFIX = "prefix"
CONF_SERVERS = "servers"
CONF_CREDS = "creds"
CONF_CA = "ca"

stone_esp32_ns = cg.esphome_ns.namespace("stone_esp32")
StoneComponent = stone_esp32_ns.class_("StoneComponent", cg.Component)

# This directory is esphome/components/stone_esp32 in a checkout of the
# stone-esp32 repo, so the library is the same checkout, at the same ref.
REPO_ROOT = Path(__file__).resolve().parents[3]

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(StoneComponent),
            cv.Required(CONF_CODE): cv.string_strict,
            cv.Required(CONF_PREFIX): cv.string_strict,
            cv.Required(CONF_SERVERS): cv.string_strict,
            cv.Required(CONF_CREDS): cv.sensitive(cv.string_strict),
            cv.Optional(CONF_CA): cv.string_strict,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
    cv.only_with_framework("esp-idf"),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_code(config[CONF_CODE]))
    cg.add(var.set_prefix(config[CONF_PREFIX]))
    cg.add(var.set_servers(config[CONF_SERVERS]))
    cg.add(var.set_creds(config[CONF_CREDS]))
    if CONF_CA in config:
        cg.add(var.set_ca(config[CONF_CA]))
    # Its own idf_component.yml brings the pinned nats-esp32.
    add_idf_component(name="stone-esp32", path=str(REPO_ROOT))
    # ESPHome leaves the bundle out unless asked. The library checks a tls://
    # server against it when the YAML gives no CA.
    require_certificate_bundle()
