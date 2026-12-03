# stone-esp32

An ESP32 as a Thing on the [Stone Age](https://github.com/stone-age-io/platform)
platform, over [nats-esp32](https://github.com/stone-age-io/nats-esp32).

nats-esp32 is a general-purpose NATS client. This is the thin layer on top that
speaks the platform's conventions for a Thing: its identity, events under its
subject prefix, the digital twin, and its commands and health. Every
convention here already exists for the platform's edge agent. This repo
reproduces them on a microcontroller and invents none.

A header-only ESP-IDF component: `include/stone_esp32.h`.

## Status

**All five phases are done and tested in QEMU. It has not yet run on a board.** The plan is
`plans/esp32-platform-layer.md` in the platform repo.

| Phase | What | State |
|---|---|---|
| 1 | Identity from NVS, connect with the Thing's `.creds`, `publish()` | Tested in QEMU |
| 2 | Reported state: `report()` into the `twin` bucket | Tested in QEMU |
| 3 | Desired state: `on_desired()` from `twin_desired`, echoed | Tested in QEMU |
| 4 | Commands and `health`, as a NATS micro service | Tested in QEMU |
| 5 | The example, the NATS role a Thing needs | Done; the role is tested in QEMU |

It depends on a pinned nats-esp32 commit until that tags 2.0.0. Both tag (this
one 0.1.0) once the boards have run nats-esp32's release checklist.

## Usage

```cpp
#include "stone_esp32.h"

// After nvs_flash_init() and the network is up:
StoneConfig config;
const char* error;
if (!stone_config_from_nvs(&config, &error)) { ESP_LOGE(TAG, "%s", error); return; }

static StoneThing thing(config);
thing.on_desired("setpoint", [](const char* json) {  // before start()
    if (json == NULL) return false;                    // the operator deleted it
    return set_setpoint(atof(json));                   // true: echoed to twin
});
thing.add_command("blink", [](NATSServiceRequest& r) {  // <prefix>.cmd.blink
    blink_led();
    r.respond("{}");
});
thing.start();  // connects; the client then runs, and reconnects, on its own task

thing.publish("events.door", "{\"open\":true}");  // -> <prefix>.events.door
thing.report("temp", "21.5");                      // -> twin, thing.<code>.temp
```

`start()` returns false for a configuration that cannot work (`thing.nats()`
is then NULL and `thing.error()` says why), or when it is not connected
within its wait. In the second case the client keeps trying. `thing.nats()`
is the nats-esp32 client, for anything this layer does not do.

The twin uses the console's two buckets, `twin` (the device writes) and
`twin_desired` (operators write), both keyed `thing.<code>.<prop>`. A report
made while disconnected is kept, and only the latest per prop is sent on
reconnect. Desired values are read on every connect, then watched; the
callback runs on the client's task.

The Thing is NATS micro service `stone-esp32`, with metadata `code`, and its
commands are endpoints on `<prefix>.cmd.<name>` with no queue group, as the
agent's are. `<prefix>.cmd.health` is always there and answers in the agent's
report shape (`ready`, `state`, `version`, `uptime`, `checks`), with a fixed
set of checks: `heap`, `nats` (reconnections and the last disconnect reason)
and `wifi` (RSSI). `version` is the app's, from `esp_app_get_description()`.

`example/` is a complete app: Wi-Fi from menuconfig, a heartbeat event at an
interval operators set as desired state, a reported value, and a `reboot`
command.

## The NATS role

A Thing needs these permissions and no more. For Thing `S01` with prefix
`sensor.S01`:

| | Subject | For |
|---|---|---|
| Publish | `sensor.S01.>` | `publish()` |
| Publish | `$KV.twin.thing.S01.>` | `report()` and the echo |
| Publish | `$JS.API.DIRECT.GET.KV_twin_desired.$KV.twin_desired.thing.S01.>` | reading desired state |
| Subscribe | `sensor.S01.cmd.>` | commands and `health` |
| Subscribe | `$KV.twin_desired.thing.S01.>` | watching desired state |
| Subscribe | `$SRV.>` | `$SRV.PING`, `INFO` and `STATS`, as the agent |
| Subscribe | `_INBOX_S01.>` | replies: the layer sets the client's inbox prefix to `_INBOX_<code>` |
| Responses | allowed, 1 per request | answering commands and `$SRV` |

Every subject names the Thing's own code, so one Thing cannot write another's
twin, read its desired state or its replies. That makes the list per Thing. Put
it in the Thing's NATS user (its publish and subscribe permission fields), with
a role that allows responses. A shared role with the code wildcarded
(`$KV.twin.thing.*.>`) is simpler and lets every Thing of the type write
every other's twin.

The QEMU tests connect every Thing with exactly this list, so CI checks it.

## Provisioning

The identity lives in NVS namespace `stone`:

| Key | Value |
|---|---|
| `creds` | The Thing's `.creds` file, downloaded from the console |
| `code` | The Thing's code, e.g. `S01` |
| `prefix` | Its resolved subject prefix, e.g. `sensor.S01` (by default `{thing_type_code}.{thing}`) |
| `servers` | Comma-separated: `tls://host:port` or `nats://host:port`, all the same scheme |
| `ca` | Optional PEM CA for `tls://`. Without it, ESP-IDF's certificate bundle checks the server |

Write it with ESP-IDF's NVS partition generator, inside the ESP-IDF
environment. A CSV:

```csv
key,type,encoding,value
stone,namespace,,
creds,file,string,S01.creds
code,data,string,S01
prefix,data,string,sensor.S01
servers,data,string,tls://nats.example.com:4222
```

```bash
python $IDF_PATH/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py \
    generate stone.csv stone-nvs.bin 0x6000
esptool.py write_flash 0x9000 stone-nvs.bin   # the default nvs partition
```

This replaces the whole `nvs` partition. These two commands have not yet been
run against a board; the QEMU tests write the same keys through the NVS API.

## Tests

`tests/qemu/` runs the layer on an emulated ESP32 against a real `nats-server`
in operator mode, on ESP-IDF 5.5 and 6.0, on every push. CI also builds the
example for ESP32, ESP32-C3, ESP32-S3 and ESP32-C6.

## License

MIT
