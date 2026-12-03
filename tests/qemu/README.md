# QEMU tests

The layer runs on an emulated ESP32 in Espressif's QEMU, over the real
nats-esp32 client (pinned in `idf_component.yml`), against a real
`nats-server` in operator mode, as a deployment runs it. Networking is QEMU's
OpenCores Ethernet MAC, so these images do not run on a real chip.

The harness is copied from nats-esp32's `tests/qemu`, trimmed to what these
scenarios use. It is a copy, not a shared module, on purpose.

- `puppet/` is the test firmware. It writes NVS the way provisioning does and
  reads it back with `stone_config_from_nvs()`. The protocol is at the top of
  `puppet/main/main.cpp`.
- The Go tests hold every scenario and assertion. The Go side is the operator:
  it makes the account, the users and their `.creds`, and the buckets.

Run them inside the ESP-IDF container:

```bash
docker run --rm -v "$PWD":/project -w /project espressif/idf:v5.5.6 tests/qemu/run.sh
```

The scenario answering a server by name needs UDP port 53, so root; the
container is root.
