# stone_esp32 for ESPHome: an ESPHome device as a Thing on the Stone Age
# platform. This file only checks the YAML and generates the C++. The work is
# the library's, include/stone_esp32.h at the root of this repo.
import logging
from pathlib import Path
import shutil

from esphome import automation
import esphome.codegen as cg
from esphome.components import web_server_base
from esphome.components.esp32 import (
    add_idf_component,
    request_http_client,
    require_certificate_bundle,
)
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_AUTH, CONF_ID, CONF_LAMBDA, CONF_NAME, CONF_TRIGGER_ID
from esphome.core import CORE
import esphome.final_validate as fv

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = []
DEPENDENCIES = ["network"]

CONF_CODE = "code"
CONF_PREFIX = "prefix"
CONF_SERVERS = "servers"
CONF_CREDS = "creds"
CONF_CA = "ca"
CONF_RESTART_AFTER_DISCONNECTED = "restart_after_disconnected"
CONF_PROP = "prop"
CONF_JSON = "json"
CONF_SUFFIX = "suffix"
CONF_DATA = "data"
CONF_DESIRED = "desired"
CONF_COMMANDS = "commands"
CONF_WEB_CONFIG = "web_config"
CONF_PLATFORM_URL = "platform_url"

# The identity. Without web_config the YAML must give all four.
IDENTITY = (CONF_CODE, CONF_PREFIX, CONF_SERVERS, CONF_CREDS)

stone_esp32_ns = cg.esphome_ns.namespace("stone_esp32")
StoneComponent = stone_esp32_ns.class_("StoneComponent", cg.Component)

# This directory is esphome/components/stone_esp32 in a checkout of the
# stone-esp32 repo, so the library is the same checkout, at the same ref.
REPO_ROOT = Path(__file__).resolve().parents[3]

# The library's ESP-IDF component name. ESP-IDF names a path dependency after
# its directory, so the library is registered from a copy in a directory of
# this name: see _library_path.
LIBRARY_NAME = "stone-esp32"
# All the header-only library needs to build: its manifest brings nats-esp32.
LIBRARY_FILES = ("CMakeLists.txt", "idf_component.yml", "include")


def _library_path():
    """Copy the library into the build directory as LIBRARY_NAME, and return it.

    The checkout can't be registered as it is. ESPHome clones a git source into
    a directory named by eight hex digits of a hash, and the dependency must
    take the directory's name. ESPHome writes the manifest with PyYAML, which
    leaves a name such as 5179e658 unquoted, and ESP-IDF reads the manifest as
    YAML 1.2, where that is a float (infinity) and 12345678 an integer, so the
    build stops with "Manifest is not valid". About one ref in 27 hashes to
    one. copy2 keeps modification times, so a copy that did not change
    rebuilds nothing.
    """
    dest = Path(CORE.relative_build_path("stone_esp32_library")) / LIBRARY_NAME
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    for name in LIBRARY_FILES:
        src = REPO_ROOT / name
        if src.is_dir():
            shutil.copytree(src, dest / name, copy_function=shutil.copy2)
        else:
            shutil.copy2(src, dest / name)
    return dest


def _identity_given(config):
    # With web_config the identity can come from the page instead, so each
    # key of it is a default the page may override.
    if not config[CONF_WEB_CONFIG]:
        missing = [k for k in IDENTITY if k not in config]
        if missing:
            raise cv.Invalid(
                f"{', '.join(missing)} required, unless web_config: true sets "
                "the identity from the web server"
            )
        if CONF_PLATFORM_URL in config:
            raise cv.Invalid(
                "platform_url needs web_config: true: the Thing's email and "
                "password are set on the page",
                path=[CONF_PLATFORM_URL],
            )
    return config


def _https_url(value):
    value = cv.string_strict(value)
    if not value.startswith("https://") or len(value) <= len("https://"):
        raise cv.Invalid("the platform URL must start https://")
    return value


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(StoneComponent),
            cv.Optional(CONF_CODE): cv.string_strict,
            cv.Optional(CONF_PREFIX): cv.string_strict,
            cv.Optional(CONF_SERVERS): cv.string_strict,
            cv.Optional(CONF_CREDS): cv.sensitive(cv.string_strict),
            cv.Optional(CONF_CA): cv.string_strict,
            # A page at /stone on the web server sets the identity, kept in
            # NVS namespace "stone" as the library provisions it. A key the
            # page sets overrides the YAML's.
            cv.Optional(CONF_WEB_CONFIG, default=False): cv.boolean,
            # The page's default platform URL. The page's Platform mode signs
            # in there as the Thing, with the email and password set on the
            # page, never in YAML.
            cv.Optional(CONF_PLATFORM_URL): _https_url,
            cv.OnlyWith(CONF_WEB_SERVER_BASE_ID, "web_server_base"): cv.use_id(
                web_server_base.WebServerBase
            ),
            # An access point can hold a station associated while dropping its
            # traffic: no retry recovers that, so the device restarts itself.
            # 0s turns it off.
            cv.Optional(
                CONF_RESTART_AFTER_DISCONNECTED, default="10min"
            ): cv.positive_time_period_seconds,
            # on_desired(): the lambda gets json, nullptr when the key is
            # deleted, and returns true to accept it (echoed to the twin).
            cv.Optional(CONF_DESIRED, default=[]): cv.ensure_list(
                cv.Schema(
                    {
                        cv.Required(CONF_PROP): cv.string_strict,
                        cv.Required(CONF_LAMBDA): cv.returning_lambda,
                    }
                )
            ),
            # add_command(): replies {} at once, then runs the actions, with
            # the request's data as x.
            cv.Optional(CONF_COMMANDS): automation.validate_automation(
                {
                    cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(
                        automation.Trigger.template(cg.std_string)
                    ),
                    cv.Required(CONF_NAME): cv.string_strict,
                }
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _identity_given,
    cv.only_on_esp32,
    cv.only_with_framework("esp-idf"),
)


def _final_validate(config):
    if not config[CONF_WEB_CONFIG]:
        return
    if CONF_WEB_SERVER_BASE_ID not in config:
        raise cv.Invalid(
            "web_config needs the web server: add web_server: to the YAML",
            path=[CONF_WEB_CONFIG],
        )
    web_server = fv.full_config.get().get("web_server", {})
    if CONF_AUTH not in web_server:
        _LOGGER.warning(
            "stone_esp32 web_config: web_server has no auth, so anybody on the "
            "network can replace this Thing's identity at /stone"
        )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if CONF_CODE in config:
        cg.add(var.set_code(config[CONF_CODE]))
    if CONF_PREFIX in config:
        cg.add(var.set_prefix(config[CONF_PREFIX]))
    if CONF_SERVERS in config:
        cg.add(var.set_servers(config[CONF_SERVERS]))
    if CONF_CREDS in config:
        cg.add(var.set_creds(config[CONF_CREDS]))
    if CONF_CA in config:
        cg.add(var.set_ca(config[CONF_CA]))
    if config[CONF_WEB_CONFIG]:
        cg.add_define("USE_STONE_ESP32_WEB_CONFIG")
        base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
        cg.add(var.set_web_server_base(base))
        if CONF_PLATFORM_URL in config:
            cg.add(var.set_platform_url(config[CONF_PLATFORM_URL]))
        # The page's Platform mode signs in over HTTPS.
        request_http_client()
    cg.add(
        var.set_restart_after_disconnected(
            config[CONF_RESTART_AFTER_DISCONNECTED].total_seconds
        )
    )
    for conf in config[CONF_DESIRED]:
        fn = await cg.process_lambda(
            conf[CONF_LAMBDA], [(cg.const_char_ptr, "json")], return_type=cg.bool_
        )
        cg.add(var.add_desired(conf[CONF_PROP], fn))
    for conf in config.get(CONF_COMMANDS, []):
        trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID])
        await automation.build_automation(trigger, [(cg.std_string, "x")], conf)
        cg.add(var.add_command(conf[CONF_NAME], trigger))
    # Its own idf_component.yml brings the pinned nats-esp32.
    add_idf_component(name=LIBRARY_NAME, path=str(_library_path()))
    # ESPHome leaves the bundle out unless asked. The library checks a tls://
    # or wss:// server against it when the YAML gives no CA.
    require_certificate_bundle()


# A bare literal is ambiguous between std::string and const char*, as in
# ESPHome's own mqtt.publish.
def _std_string(config, value):
    return f"std::string({automation.flash_string(config, value)})"


# stone_esp32.report: reported state, the library's report(). The value is
# JSON: a number as is, a string in quotes.
automation.register_apply_action(
    "stone_esp32.report",
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(StoneComponent),
            cv.Required(CONF_PROP): cv.templatable(cv.string_strict),
            cv.Required(CONF_JSON): cv.templatable(cv.string),
        }
    ),
    automation.ApplyCall(
        "report({}, {})",
        ((CONF_PROP, "std::string", _std_string), (CONF_JSON, "std::string", _std_string)),
    ),
)

# stone_esp32.connected: true while the client is connected.
automation.register_apply_condition(
    "stone_esp32.connected",
    cv.Schema({cv.GenerateID(): cv.use_id(StoneComponent)}),
    "is_connected()",
)

# stone_esp32.publish: an event on <prefix>.<suffix>, the library's publish().
automation.register_apply_action(
    "stone_esp32.publish",
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(StoneComponent),
            cv.Required(CONF_SUFFIX): cv.templatable(cv.string_strict),
            cv.Required(CONF_DATA): cv.templatable(cv.string),
        }
    ),
    automation.ApplyCall(
        "publish({}, {})",
        ((CONF_SUFFIX, "std::string", _std_string), (CONF_DATA, "std::string", _std_string)),
    ),
)
