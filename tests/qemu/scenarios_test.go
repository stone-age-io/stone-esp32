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
