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

It depends on a pinned nats-esp32 commit until that tags 2.0.0. This one tags
0.1.0 after that, once a board has run the release checklist below.

The ESPHome component (below) is phase 6, in four steps. The plan is
`plans/esp32-esphome.md` in the platform repo. It has not yet run on a board,
and ships in 0.2.0, after its own checklist.

| Step | What | State |
|---|---|---|
| 6.1 | The component connects; CI compiles it, also from git as users get it | Compiles in CI |
| 6.2 | `stone_esp32.report` and `stone_esp32.publish` | Compiles in CI |
| 6.3 | `desired:` and `commands:`, run in ESPHome's loop | Compiles in CI |
| 6.4 | The ESPHome section below, its board checklist, `x` in commands, `stone_esp32.connected` | Written; the checklist has not run |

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

A device that has been disconnected for ten minutes restarts itself. Set
`thing.restart_after_disconnected_s` before `start()` to change that, or to 0
to turn it off. This is not a substitute for the client's own retrying, which
handles every outage it can: it is for the one it cannot. An access point
that keeps a station associated while it stops carrying the station's traffic
raises no disconnect event, so nothing re-runs DHCP, and the client then
retries a name it can no longer resolve for as long as it is left alone — a
device dead until someone power-cycles it. A restart clears that in seconds.
The watchdog runs from `start()`, so it also catches a device that never
reached the server at all.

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

## ESPHome

`esphome/components/stone_esp32` makes an ESPHome device a Thing. It wraps
this library: the YAML gives the identity, and actions, lambdas and triggers
make the library's calls. It needs the ESP-IDF framework, and is built against
ESPHome 2026.11.2 (ESP-IDF 5.5.6).

```yaml
external_components:
  - source: github://stone-age-io/stone-esp32@v0.2.0

esp32:
  board: esp32dev
  framework:
    type: esp-idf

stone_esp32:
  id: stone
  code: S01
  prefix: sensor.S01
  servers: tls://nats.example.com:4222
  creds: !secret stone_creds   # the .creds file the console downloads
  # ca: optional PEM; without it, ESP-IDF's certificate bundle
  # restart_after_disconnected: 10min   # 0s turns it off

  desired:
    - prop: heartbeat
      lambda: |-                 # json is nullptr when the key is deleted
        if (json == nullptr) return false;
        if (strcmp(json, "true") == 0) id(heartbeat_on) = true;
        else if (strcmp(json, "false") == 0) id(heartbeat_on) = false;
        else return false;       // refused: not echoed, the console shows it differs
        return true;             // accepted: echoed to the twin

  commands:
    - name: restart              # sensor.S01.cmd.restart
      then:
        - lambda: 'App.safe_reboot();'
```

| YAML | The library | Notes |
|---|---|---|
| `stone_esp32.report: {prop, json}` | `report()` | The value is JSON: a number as is, a string in quotes |
| `stone_esp32.publish: {suffix, data}` | `publish()` | On `<prefix>.<suffix>` |
| `desired:` | `on_desired()` | The lambda runs in ESPHome's loop. It returns true to accept, and the component echoes the value |
| `commands:` | `add_command()` | Replies `{}` at once, then runs the actions with the request's data as `x` |
| `stone_esp32.connected` | | A condition: true while connected |
| `id(stone).thing()` | the `StoneThing` | In a lambda, for anything else. `.nats()` on it is the client. Their callbacks run on the client's task, not the loop |

`health` and the `stone-esp32` service come with the library. A command
cannot answer with data: its reply goes on the client's task, before the
actions run. `esphome/example.yaml` uses every row.

**The credential is compiled into the firmware.** Anyone with the firmware
image has the Thing's credential: turn on ESP-IDF's flash encryption if that
matters. To rotate it, download a new `.creds` from the console and flash
again; OTA works.

### Board checklist

Before a tag, on one board with `esphome/example.yaml`, from git at the
commit being tagged:

1. It connects over Wi-Fi, and `$SRV.PING` finds `stone-esp32` with its code.
2. `thing.S01.rssi` appears in the twin.
3. Desired `heartbeat` `false` stops the heartbeat and is echoed. `"maybe"` is
   refused, and the console shows it differs. Deleting the key changes nothing.
4. `sensor.S01.cmd.say` with data `hi` replies `{}` and logs `say: hi`.
5. `health` shows the `wifi` check with an RSSI.
6. With the server stopped and started again, it reconnects and 2 to 5 still hold.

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
| `servers` | Comma-separated: `nats://`, `tls://`, `ws://` or `wss://host:port`, all the same scheme |
| `ca` | Optional PEM CA for `tls://` and `wss://`. Without it, ESP-IDF's certificate bundle checks the server |

`ws://` and `wss://` dial the server's WebSocket listener, the one the console
uses, rather than its client port. A URL may carry the path a reverse proxy
routes on (`wss://host/nats`); without one it is `/`, as a browser dials. The
port defaults to 4222 for `nats://` and `tls://`, 80 for `ws://` and 443 for
`wss://`. Reach for WebSocket when TLS already terminates at a proxy holding a
public certificate, or when a device's network lets out port 443 and nothing
else.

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

This replaces the whole `nvs` partition, so it rewrites the identity whole: to
move a board between servers, generate a new image rather than editing keys.
Both commands have been run against an ESP32-S3.

## Tests

`tests/qemu/` runs the layer on an emulated ESP32 against a real `nats-server`
in operator mode, on ESP-IDF 5.5 and 6.0, on every push. CI also builds the
example for ESP32, ESP32-C3, ESP32-S3 and ESP32-C6.

The scenarios dial `nats://`, `tls://` and `wss://`, so each transport is
checked against a real server. Plain `ws://` is the same path with TLS off and
has only been run by hand.

## Releasing

### Release checklist

This checks what QEMU cannot: the provisioning commands, the certificate bundle,
and Wi-Fi. nats-esp32's own checklist covers the client. Run it on one board,
with `example/` for Thing `S01` and prefix `sensor.S01`:

1. **Provisioning.** Write NVS with the CSV and the two commands under
   Provisioning, with no `ca` key and a `tls://` or `wss://` server whose
   certificate a public CA issued — a `wss://` endpoint behind a proxy that
   terminates TLS counts, and is often the one already holding such a
   certificate. The log shows `Thing S01, publishing on sensor.S01.>`. If no
   such server is at hand, add `ca`, and note that the bundle went unchecked.
2. **Service and health.** `nats micro info stone-esp32` shows metadata
   `code` `S01`. `nats request sensor.S01.cmd.health ''` shows the `wifi` check with
   an RSSI.
3. **Twin.** `thing.S01.free_heap` appears in the `twin` bucket. Set desired
   `interval` to `10`: heartbeats come every 10 s, and `10` is echoed. Set it to
   `1`: it is refused, and the console shows it differs.
4. **Reboot.** `nats request sensor.S01.cmd.reboot ''` replies
   `{"rebooting":true}`. The device restarts, reconnects and reports
   `free_heap` again.
5. **The watchdog.** Block the board at the access point — block it, rather
   than turning the access point off: a station that is deauthenticated
   reconnects on its own, and this step is about the outage where it is not.
   The log shows the connect failing, first on the address it had and then on
   the name. Within `restart_after_disconnected_s` the device restarts itself,
   says why, and comes back. Unblock it and check the log says it was the
   watchdog, not a crash: a device that reboots in a loop looks the same from
   the console.

### Tagging

1. **0.1.0**, after nats-esp32 tags `v2.0.0`. In `idf_component.yml`, set the
   nats-esp32 pin to `version: "v2.0.0"` and `version:` to `0.1.0`, the same
   as `STONE_ESP32_VERSION`. Commit, wait for CI to pass, then tag `v0.1.0`.
2. **0.2.0**, after the ESPHome board checklist passes. Set `version:` and
   `STONE_ESP32_VERSION` to `0.2.0`, then commit, wait for CI to pass, and tag
   `v0.2.0`. That is the tag the ESPHome section's `source:` names.

### Results

Both checklists, run on 2026-12-08 at `b503f26`.

The library's, on an ESP32-S3 (XIAO, 8 MB flash) over `wss://` against a
public certificate, with no `ca` key: all five steps. Desired `interval` 10
accepted and echoed, heartbeats 10.0 s apart once settled, `1` refused with
the twin holding 10. A change takes effect only after the current sleep ends,
so up to the old interval passes first. The watchdog restarted the board
600 s after the connection went, and it was serving again 8 s later.

ESPHome's, on an ESP32-C6 (DevKitC-1, 4 MB flash) with ESPHome 2026.11.2:
all six steps, as code `S02` rather than `S01`, with the S3 live on the same
bus throughout. Step 6 by blocking the board at the access point rather than
stopping the server, which is production: one reconnection, network, with the
uptime unbroken.

Heap held for 55 minutes rather than the hour: 206084 bytes free at the start
and 206060 at t=55, with the low-water mark fixed at 197956 after one early
step. The last sample was lost to a reflash.

Transports: `tls://` on the S3 against a private CA by IP, upgrading through
mbedTLS to TLS 1.3; `wss://` on both boards against the certificate bundle;
`nats://` in QEMU only, and `ws://` by hand only. The WebSocket transport
costs about 29 KB of heap over `tls://` on the same board — 206164 bytes free
against 235400.

## License

MIT
