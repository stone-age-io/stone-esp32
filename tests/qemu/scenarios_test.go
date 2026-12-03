package qemu_test

// One test per scenario in the plan (plans/esp32-platform-layer.md in the
// platform repo). Each names the phase it belongs to. The client's own
// behaviour is tested in nats-esp32; these test the layer.

import (
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/nats-io/nats.go"
)

// provision writes NVS namespace stone, as the README's CSV does.
func provision(d *device, kv map[string]string) {
	for k, v := range kv {
		d.must("nvs " + k + " " + b64(v))
	}
}

// Phase 1: the identity comes from NVS. TLS against the run's CA, by name,
// with only the Thing's .creds file; publish lands under its prefix.
func TestIdentityFromNVS(t *testing.T) {
	startDNS(t, serverName)
	p := newPKI(t)
	a := startOperatorServer(t, p)
	_, peerJWT, peerSeed, _ := a.user()
	peer := a.s.peer(t, nats.UserJWTAndSeed(peerJWT, string(peerSeed)))
	_, _, _, creds := a.user()

	d := bootDevice(t)
	d.checkSockets()
	d.must("dns " + hostFromDevice)
	provision(d, map[string]string{
		"creds":   string(creds),
		"code":    "S01",
		"prefix":  "sensor.S01",
		"servers": "tls://" + serverName + ":" + strconv.Itoa(a.s.port),
		"ca":      string(p.ca.certPEM),
	})
	d.must("start")

	sub, err := peer.SubscribeSync("sensor.S01.>")
	if err != nil {
		t.Fatal(err)
	}
	_ = peer.Flush()
	d.must("publish events.door " + b64(`{"open":true}`))
	m, err := sub.NextMsg(10 * time.Second)
	if err != nil || m.Subject != "sensor.S01.events.door" || string(m.Data) != `{"open":true}` {
		t.Fatalf("got %v, %v", m, err)
	}
}

// Phase 1: an identity that cannot work is refused at start, saying why,
// before anything dials a server.
func TestBadIdentityRefused(t *testing.T) {
	d := bootDevice(t)
	d.checkSockets()
	want := func(substr string) {
		t.Helper()
		if r := d.do("start"); !strings.HasPrefix(r, "@err") || !strings.Contains(r, substr) {
			t.Fatalf("want @err naming %q, got: %s", substr, r)
		}
	}

	want("namespace stone is missing")
	provision(d, map[string]string{"creds": "x"})
	want("stone/code is missing")
	provision(d, map[string]string{"code": "S01", "prefix": "sensor.S01", "servers": "http://10.0.2.2:4222"})
	want("must start nats:// or tls://")
	provision(d, map[string]string{"servers": "nats://10.0.2.2:4222,tls://10.0.2.2:4223"})
	want("mix nats:// and tls://")
	provision(d, map[string]string{"servers": "nats://10.0.2.2:4222"})
	want(".creds file does not hold")
}

// thingAt provisions and starts a Thing on a plain server: code S01, prefix
// sensor.S01, its own .creds.
func thingAt(t *testing.T, a *account, d *device) {
	t.Helper()
	_, _, _, creds := a.user()
	provision(d, map[string]string{
		"creds":   string(creds),
		"code":    "S01",
		"prefix":  "sensor.S01",
		"servers": "nats://" + hostFromDevice + ":" + strconv.Itoa(a.s.port),
	})
	d.must("start")
}

// operatorKV opens (creating if need be) a bucket as the console does: the
// twin's shape, history 10, file storage (ui/src/utils/twin.ts).
func operatorKV(t *testing.T, a *account, bucket string) nats.KeyValue {
	t.Helper()
	_, peerJWT, peerSeed, _ := a.user()
	js, err := a.s.peer(t, nats.UserJWTAndSeed(peerJWT, string(peerSeed))).JetStream()
	if err != nil {
		t.Fatal(err)
	}
	kv, err := js.CreateKeyValue(&nats.KeyValueConfig{Bucket: bucket, History: 10, Storage: nats.FileStorage})
	if err != nil {
		t.Fatal(err)
	}
	return kv
}

// waitValue waits for a key to hold want.
func waitValue(t *testing.T, kv nats.KeyValue, key, want string) {
	t.Helper()
	deadline := time.Now().Add(15 * time.Second)
	for {
		e, err := kv.Get(key)
		if err == nil && string(e.Value()) == want {
			return
		}
		if time.Now().After(deadline) {
			t.Fatalf("%s: want %q, got %v, %v", key, want, e, err)
		}
		time.Sleep(100 * time.Millisecond)
	}
}

// Phase 2: report() puts thing.<code>.<prop> in twin. Reports made while the
// server is down are kept, and only the latest per prop is sent on reconnect.
func TestReportedState(t *testing.T) {
	a := startOperatorServer(t, nil)
	twin := operatorKV(t, a, "twin")
	d := bootDevice(t)
	d.checkSockets()
	thingAt(t, a, d)

	d.must("report temp " + b64("21.5"))
	waitValue(t, twin, "thing.S01.temp", "21.5")
	if r := d.do("report bad..prop " + b64("1")); !strings.HasPrefix(r, "@err") {
		t.Fatalf("a prop that is not a KV key was accepted: %s", r)
	}

	a.s.stop()
	d.event("disconnected", 15*time.Second)
	d.must("report temp " + b64("22.0"))
	d.must("report temp " + b64("22.5"))
	a.s.start(t)
	d.event("connected", 45*time.Second)
	waitValue(t, twin, "thing.S01.temp", "22.5")

	hist, err := twin.History("thing.S01.temp")
	if err != nil {
		t.Fatal(err)
	}
	var got []string
	for _, e := range hist {
		got = append(got, string(e.Value()))
	}
	if strings.Join(got, ",") != "21.5,22.5" {
		t.Fatalf("history %v: want only 21.5 and the latest, 22.5", got)
	}
}

// Phase 3: on_desired gets thing.<code>.<prop> from twin_desired: what was set
// before it connected, then each change. An accepted value is echoed to twin,
// a refused one is not, and a deleted key is delivered as NULL.
func TestDesiredState(t *testing.T) {
	a := startOperatorServer(t, nil)
	twin := operatorKV(t, a, "twin")
	desired := operatorKV(t, a, "twin_desired")
	if _, err := desired.PutString("thing.S01.setpoint", "20"); err != nil {
		t.Fatal(err)
	}

	d := bootDevice(t)
	d.checkSockets()
	d.must("desired setpoint 1")
	d.must("desired mode 0")
	thingAt(t, a, d)

	want := func(prop, value string) {
		t.Helper()
		enc := "-"
		if value != "" {
			enc = b64(value)
		}
		if e := d.event("desired "+prop, 15*time.Second); e != "desired "+prop+" "+enc {
			t.Fatalf("want desired %s %q, got: %s", prop, value, e)
		}
	}

	want("setpoint", "20") // set before boot
	waitValue(t, twin, "thing.S01.setpoint", "20")

	if _, err := desired.PutString("thing.S01.setpoint", "21"); err != nil {
		t.Fatal(err)
	}
	want("setpoint", "21") // set while running
	waitValue(t, twin, "thing.S01.setpoint", "21")

	if _, err := desired.PutString("thing.S01.mode", "eco"); err != nil {
		t.Fatal(err)
	}
	want("mode", "eco")
	// The device's puts arrive in order: once 22 is echoed, a mode echo
	// would already be there.
	if _, err := desired.PutString("thing.S01.setpoint", "22"); err != nil {
		t.Fatal(err)
	}
	want("setpoint", "22")
	waitValue(t, twin, "thing.S01.setpoint", "22")
	if e, err := twin.Get("thing.S01.mode"); err != nats.ErrKeyNotFound {
		t.Fatalf("a refused value was echoed: %v, %v", e, err)
	}

	if err := desired.Delete("thing.S01.setpoint"); err != nil {
		t.Fatal(err)
	}
	want("setpoint", "")
}
