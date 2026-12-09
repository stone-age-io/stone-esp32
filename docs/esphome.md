# ESPHome

`esphome/components/stone_esp32` makes an ESPHome device a Thing, for a device
whose sensors are better described in YAML than written in C++. It wraps
[stone-esp32](../README.md): the YAML gives the identity, and actions, lambdas
and triggers make the library's calls. It needs the ESP-IDF framework, and is
built against ESPHome 2026.11.2 (ESP-IDF 5.5.6).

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

## Board checklist

Before a tag, on one board with `esphome/example.yaml`, from git at the
commit being tagged:

1. It connects over Wi-Fi, and `$SRV.PING` finds `stone-esp32` with its code.
2. `thing.S01.rssi` appears in the twin.
3. Desired `heartbeat` `false` stops the heartbeat and is echoed. `"maybe"` is
   refused, and the console shows it differs. Deleting the key changes nothing.
4. `sensor.S01.cmd.say` with data `hi` replies `{}` and logs `say: hi`.
5. `health` shows the `wifi` check with an RSSI.
6. With the server stopped and started again, it reconnects and 2 to 5 still hold.
