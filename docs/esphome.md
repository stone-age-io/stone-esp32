# ESPHome

`esphome/components/stone_esp32` makes an ESPHome device a Thing on the Stone
Age platform. The YAML gives the identity. Actions, lambdas and triggers make
the calls of [stone-esp32](../README.md), the C++ library under the component.

Use the component for a device whose sensors ESPHome already reads. Use the
library on its own for a device whose work is C++ anyway. Both run the same
code. The component only puts YAML in front of it.

## 1. What You Need

| | |
|---|---|
| Chip | An ESP32. The component refuses every other chip. |
| Framework | ESP-IDF. The component refuses the Arduino framework. |
| Network | A `wifi:` or `ethernet:` block. The component starts after Wi-Fi. |
| ESPHome | The component is built against 2026.11.2 (ESP-IDF 5.5.6). |
| A Thing | Its code, its subject prefix, its `.creds` file, and a NATS user with the permissions in [The NATS role](../README.md#the-nats-role). |

## 2. The Smallest Device

```yaml
external_components:
  - source: github://stone-age-io/stone-esp32@v0.2.0

esp32:
  board: esp32dev
  framework:
    type: esp-idf

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

stone_esp32:
  id: stone
  code: S01
  prefix: sensor.S01
  servers: tls://nats.example.com:4222
  creds: !secret stone_creds
```

This device connects. It answers `$SRV.PING`, `$SRV.INFO`, `$SRV.STATS` and
`sensor.S01.cmd.health`, which the library provides. It says nothing else
until the YAML adds a report, an event or a command.

`esphome/example.yaml` is a complete device that uses every feature on this
page. CI compiles it for each chip, and the board checklist at the end of this
page runs it on hardware.

## 3. Configuration

| Key | Type | Default | What it does |
|---|---|---|---|
| `code` | string | required | The Thing's code. Every subject and every twin key carries it. |
| `prefix` | string | required | The Thing's subject prefix, such as `sensor.S01`. |
| `servers` | string | required | One URL, or several separated by commas: `nats://`, `tls://`, `ws://` or `wss://host:port[/path]`. The client moves to the next URL after a failure. |
| `creds` | string | required | The Thing's `.creds` file, as the console downloads it. Keep it in `secrets.yaml`. |
| `ca` | string | the certificate bundle | A PEM certificate for the server's CA. Without it, the device checks the server against ESP-IDF's certificate bundle. |
| `restart_after_disconnected` | time | `10min` | The device restarts itself after this long with no connection. `0s` stops that. |
| `desired` | list | empty | Desired state. See §5. |
| `commands` | list | empty | Commands. See §6. |

An access point can hold a station associated and still drop its traffic. No
retry recovers from that, which is why `restart_after_disconnected` exists.

> [!NOTE]
> **The TLS handshake budget**
> A NATS server closes any TLS handshake that outlasts `tls.timeout`, which
> defaults to 2 seconds. An ESP32 that verifies a public certificate chain
> needs more than that. Raise the budget on any server the device dials. The
> [nats-esp32](https://github.com/stone-age-io/nats-esp32#readme) README has
> the measurements.

## 4. Reported State

`stone_esp32.report` writes one twin property.

```yaml
sensor:
  - platform: wifi_signal
    name: rssi
    update_interval: 60s
    on_value:
      - stone_esp32.report:
          prop: rssi
          json: !lambda 'return to_string((int) x);'
```

The value goes to the `twin` bucket at `thing.S01.rssi`. Only this device
writes that bucket's keys.

`json` is JSON. A number goes as it is, and a string needs quotes inside the
value. Both `prop` and `json` accept templates.

A property name holds letters, digits, `-`, `_`, `/`, `=` and `.`. It cannot
start or end with `.`, and it cannot hold two dots together.

While the device is disconnected, the library keeps the latest value for each
property and sends it on the next connect.

## 5. Desired State

`desired:` watches one twin property and runs a lambda when an operator
changes it.

```yaml
stone_esp32:
  desired:
    - prop: heartbeat
      lambda: |-
        if (json == nullptr) return false;   // the key was deleted
        if (strcmp(json, "true") == 0) id(heartbeat_on) = true;
        else if (strcmp(json, "false") == 0) id(heartbeat_on) = false;
        else return false;                   // refused
        return true;                         // accepted, and echoed
```

The lambda receives `json`, the value an operator set at `thing.S01.heartbeat`
in the `twin_desired` bucket. It receives `nullptr` when somebody deletes the
key.

Return `true` to accept the value. The component then echoes the same value to
`thing.S01.heartbeat` in the `twin` bucket. Return `false` to refuse it.
Nothing is echoed, and the console shows that the desired value differs from
the reported one.

The lambda runs on every connect, with what changed while the device was away.
It runs again on every change.

> [!NOTE]
> **Pair a desired key with an echo, never with a measurement**
> Desired `setpoint` echoes `setpoint`. The temperature the device measures is
> a report of its own.

## 6. Commands

```yaml
stone_esp32:
  commands:
    - name: restart          # sensor.S01.cmd.restart
      then:
        - delay: 500ms
        - lambda: 'App.safe_reboot();'
    - name: say              # sensor.S01.cmd.say
      then:
        - logger.log:
            format: "say: %s"
            args: [x.c_str()]
```

Each command is an endpoint of the Thing's micro service, on
`<prefix>.cmd.<name>`. The request's payload reaches the actions as `x`, a
`std::string`.

The component answers `{}` as soon as the request arrives, before the actions
run. A command cannot answer with data. Use `stone_esp32.report` or
`stone_esp32.publish` when the caller needs a result.

A command name holds letters, digits, `-` and `_`. `health` is the library's
own endpoint, and the component refuses that name.

## 7. Events and the Connected Condition

`stone_esp32.publish` sends an event on `<prefix>.<suffix>`. Start the suffix
with the platform's channel: `evt.` for an event, such as `evt.door`, or
`heartbeat` alone for liveness, as the example below does.

```yaml
interval:
  - interval: 60s
    then:
      - if:
          condition:
            and:
              - stone_esp32.connected:
              - lambda: 'return id(heartbeat_on);'
          then:
            - stone_esp32.publish:
                suffix: heartbeat
                data: '{}'
```

`stone_esp32.connected` is true while the client holds a connection. Both
`suffix` and `data` accept templates.

NATS does not store an event unless a JetStream stream covers its subject. A
reported value stays in the twin bucket. Publish an event for something that
happened. Report a value for what is true now.

## 8. Where Your Code Runs

| What | Runs on |
|---|---|
| `desired:` lambdas | ESPHome's loop |
| `commands:` actions | ESPHome's loop |
| `stone_esp32.report` and `stone_esp32.publish` | The task that calls them, usually the loop |
| Callbacks you register on `id(stone).thing()` | The NATS client's task |

The library calls back on the client's task, and ESPHome entities accept calls
only from the loop. The component therefore queues each desired value and each
command, then runs it in the next loop pass. Your lambdas and your actions can
touch entities.

`id(stone).thing()` gives the `StoneThing`, for anything the YAML does not do.
`.nats()` on it gives the NATS client. A callback you register that way runs
on the client's task. It must not touch entities, and it must stay short.

The actions do nothing before the component starts. `report()` and `publish()`
return false until then.

## 9. The Credential

> [!WARNING]
> **The credential is compiled into the firmware**
> Anybody who has the firmware image has the Thing's credential. Enable
> ESP-IDF's flash encryption if that matters.

Keep `creds` in `secrets.yaml`, and keep `secrets.yaml` out of version
control.

To rotate the credential, download a new `.creds` file from the console, then
build and flash again. OTA works.

The C++ library reads its credential from NVS instead, so one build serves
every device of a type. [Provisioning](../README.md#provisioning) describes
that partition.

## 10. What the Log Shows

At startup the component prints the code, the prefix, the servers, and whether
the CA came from the YAML or from the certificate bundle. It prints each
desired property and each command subject. It never prints the credential.

Three mistakes fail the component at startup, each with a log line:

1. A `desired` property name that the twin bucket does not accept as a key.
2. A `commands` name that holds another character, or the name `health`.
3. A configuration the client cannot use, such as a server URL it cannot read.

If the network is not ready when the component starts, the client keeps trying
on its own task. The log records that at debug level.

## 11. Board Checklist

Before a tag, on one board with `esphome/example.yaml`, from git at the
commit being tagged:

1. It connects over Wi-Fi, and `$SRV.PING` finds `stone-esp32` with its code.
2. `thing.S01.rssi` appears in the twin.
3. Desired `heartbeat` `false` stops the heartbeat and is echoed. `"maybe"` is
   refused, and the console shows it differs. Deleting the key changes nothing.
4. `sensor.S01.cmd.say` with data `hi` replies `{}` and logs `say: hi`.
5. `health` shows the `wifi` check with an RSSI.
6. With the server stopped and started again, it reconnects and 2 to 5 still hold.
