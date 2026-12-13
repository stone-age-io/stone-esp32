package qemu_test

// The platform bootstrap: stone_platform_bootstrap() against a fake Stone Age
// platform, the three routes it calls, over HTTPS with the run's CA. The fake
// answers as PocketBase and the platform's hooks do (platform repo,
// hooks/key_routes.go and the things and nats_users rules); the NATS server
// it signs for is real, so a credential that works is one that connects.

import (
	"crypto/rand"
	"crypto/tls"
	"encoding/hex"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/nats-io/jwt/v2"
	"github.com/nats-io/nats.go"
	"github.com/nats-io/nkeys"
)

const natsUserID = "natsuser0000001"

// fakePlatform is one Thing on a platform: its login, and its NATS identity,
// held by the platform (creds) or by the device (deviceKey).
type fakePlatform struct {
	t      *testing.T
	a      *account // signs the JWT for an enrolled key; nil without a server
	srv    *httptest.Server
	url    string // as the device reaches it, by name
	code   string
	prefix string

	mu        sync.Mutex
	identity  string
	password  string
	token     string
	deviceKey bool
	creds     string // a platform-held identity's .creds
	publicKey string // a device-held identity's enrolled key
	jwt       string
	conflict  bool // answer the next enrollment 409, as a race with an admin would
	enrolls   int  // keys enrolled
	signins   int
}

func startPlatform(t *testing.T, p *pki, a *account, code, prefix string) *fakePlatform {
	t.Helper()
	f := &fakePlatform{t: t, a: a, code: code, prefix: prefix, identity: "s01@things.test", password: "correct horse"}
	mux := http.NewServeMux()
	mux.HandleFunc("POST /api/collections/things/auth-with-password", f.signIn)
	mux.HandleFunc("POST /api/me/keys", f.enroll)
	mux.HandleFunc("GET /api/collections/nats_users/records/{id}", f.natsUser)
	f.srv = httptest.NewUnstartedServer(mux)
	ln, err := net.Listen("tcp", "0.0.0.0:0")
	if err != nil {
		t.Fatal(err)
	}
	f.srv.Listener = ln
	pair, err := tls.X509KeyPair(p.server.certPEM, p.server.keyPEM)
	if err != nil {
		t.Fatal(err)
	}
	f.srv.TLS = &tls.Config{Certificates: []tls.Certificate{pair}}
	f.srv.StartTLS()
	t.Cleanup(f.srv.Close)
	f.url = "https://" + serverName + ":" + strconv.Itoa(ln.Addr().(*net.TCPAddr).Port)
	return f
}

func pbError(w http.ResponseWriter, status int, msg string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]any{"status": status, "message": msg, "data": map[string]any{}})
}

func reply(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(v)
}

// user is the nats_users record as the Thing may read it.
func (f *fakePlatform) user() map[string]any {
	return map[string]any{
		"id":         natsUserID,
		"public_key": f.publicKey,
		"jwt":        f.jwt,
		"creds_file": f.creds,
		"device_key": f.deviceKey,
		"active":     true,
	}
}

// authorized is true when the request carries the token the last sign-in
// gave, as PocketBase takes it: the bare token, no "Bearer".
func (f *fakePlatform) authorized(r *http.Request) bool {
	return f.token != "" && r.Header.Get("Authorization") == f.token
}

func (f *fakePlatform) signIn(w http.ResponseWriter, r *http.Request) {
	var body struct{ Identity, Password string }
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		pbError(w, 400, "Something went wrong while processing your request.")
		return
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	f.signins++
	if body.Identity != f.identity || body.Password != f.password {
		pbError(w, 400, "Failed to authenticate.")
		return
	}
	tok := make([]byte, 24)
	_, _ = rand.Read(tok)
	f.token = hex.EncodeToString(tok)
	record := map[string]any{
		"id":             "thing0000000001",
		"collectionName": "things",
		"code":           f.code,
		"email":          f.identity,
		"nats_user":      natsUserID,
	}
	if r.URL.Query().Get("expand") == "nats_user" {
		record["expand"] = map[string]any{"nats_user": f.user()}
	}
	reply(w, map[string]any{"token": f.token, "record": record})
}

// enroll is POST /api/me/keys: the key the device made, refused when another
// is enrolled, accepted again when it is the same.
func (f *fakePlatform) enroll(w http.ResponseWriter, r *http.Request) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if !f.authorized(r) {
		pbError(w, 401, "The request requires valid record authorization token.")
		return
	}
	var body struct {
		NatsPublicKey string `json:"nats_public_key"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil || body.NatsPublicKey == "" {
		pbError(w, 400, "send nats_public_key, nebula_public_key, or both")
		return
	}
	switch {
	case !f.deviceKey:
		pbError(w, 400, "nats identity: the public key is not device-held")
	case !nkeys.IsValidPublicUserKey(body.NatsPublicKey):
		pbError(w, 400, "nats identity: invalid device key")
	case f.conflict || (f.publicKey != "" && f.publicKey != body.NatsPublicKey):
		f.conflict = false
		pbError(w, 409, "a different key is already enrolled for this thing's NATS identity")
	case f.publicKey == body.NatsPublicKey:
		reply(w, map[string]any{"enrolled": []string{"nats"}})
	default:
		userJWT, err := thingClaims(body.NatsPublicKey, f.code, f.prefix).Encode(f.a.key)
		if err != nil {
			pbError(w, 500, err.Error())
			return
		}
		f.publicKey, f.jwt = body.NatsPublicKey, userJWT
		f.enrolls++
		reply(w, map[string]any{"enrolled": []string{"nats"}})
	}
}

func (f *fakePlatform) natsUser(w http.ResponseWriter, r *http.Request) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if !f.authorized(r) {
		pbError(w, 404, "The requested resource wasn't found.")
		return
	}
	if r.PathValue("id") != natsUserID {
		pbError(w, 404, "The requested resource wasn't found.")
		return
	}
	reply(w, f.user())
}

// revoke drops the device's key, as an owner revoking it on the platform does.
func (f *fakePlatform) revoke() {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.publicKey, f.jwt = "", ""
}

func (f *fakePlatform) state() (publicKey string, enrolls int) {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.publicKey, f.enrolls
}

// bootstrap sends the platform command and returns the reply. Up to three
// HTTPS requests, each a TLS handshake in QEMU, so it waits longer than do.
func bootstrap(d *device, url, identity, password, ca string) string {
	d.t.Helper()
	// An empty field is "-": its base64 would be no field at all.
	arg := func(s string) string {
		if s == "" {
			return "-"
		}
		return b64(s)
	}
	if _, err := d.stdin.Write([]byte("platform " + arg(url) + " " + arg(identity) + " " + arg(password) + " " + arg(ca) + "\n")); err != nil {
		d.t.Fatal(err)
	}
	return d.reply(6 * handshakeTimeout)
}

func mustBootstrap(d *device, f *fakePlatform, ca string) {
	d.t.Helper()
	r := bootstrap(d, f.url, f.identity, f.password, ca)
	if r != "@ok "+f.code {
		d.t.Fatalf("platform: %s", r)
	}
}

func wantRefused(d *device, r, substr string) {
	d.t.Helper()
	if !strings.HasPrefix(r, "@err ") || !strings.Contains(r, substr) {
		d.t.Fatalf("want @err ... %q, got %s", substr, r)
	}
}

// publishes checks the started device's identity end to end: an event it
// publishes reaches a peer under its prefix.
func publishes(t *testing.T, d *device, peer *nats.Conn, prefix string) {
	t.Helper()
	sub, err := peer.SubscribeSync(prefix + ".>")
	if err != nil {
		t.Fatal(err)
	}
	_ = peer.Flush()
	d.must("publish events.door " + b64(`{"open":true}`))
	m, err := sub.NextMsg(10 * time.Second)
	if err != nil || m.Subject != prefix+".events.door" {
		t.Fatalf("got %v, %v", m, err)
	}
	_ = sub.Unsubscribe()
}

// The platform holds the key: the device takes the .creds the platform
// made, keeps no seed of its own, and connects with it.
func TestPlatformHeldKey(t *testing.T) {
	startDNS(t, serverName)
	p := newPKI(t)
	a := startOperatorServer(t, p)
	_, peerJWT, peerSeed, _ := a.user()
	peer := a.s.peer(t, nats.UserJWTAndSeed(peerJWT, string(peerSeed)))
	f := startPlatform(t, p, a, "S01", "sensor.S01")
	f.creds = string(a.thing("S01", "sensor.S01"))

	d := bootDevice(t)
	d.checkSockets()
	d.must("dns " + hostFromDevice)
	provision(d, map[string]string{
		"prefix":  "sensor.S01",
		"servers": "tls://" + serverName + ":" + strconv.Itoa(a.s.port),
		"ca":      string(p.ca.certPEM),
	})
	mustBootstrap(d, f, string(p.ca.certPEM))
	if r := d.must("hasseed"); r != "no" {
		t.Fatalf("a platform-held key left a seed on the device: hasseed %s", r)
	}
	d.must("start")
	publishes(t, d, peer, "sensor.S01")
}

// The device holds the key: it makes a seed, stores it, enrolls the public
// key, and builds its .creds from the JWT the platform signs. Run again, it
// uses the same key without enrolling. After the key is revoked it makes a
// new one, and never sends the dropped key again.
func TestDeviceHeldKey(t *testing.T) {
	startDNS(t, serverName)
	p := newPKI(t)
	a := startOperatorServer(t, p)
	_, peerJWT, peerSeed, _ := a.user()
	peer := a.s.peer(t, nats.UserJWTAndSeed(peerJWT, string(peerSeed)))
	f := startPlatform(t, p, a, "S01", "sensor.S01")
	f.deviceKey = true
	ca := string(p.ca.certPEM)

	d := bootDevice(t)
	d.checkSockets()
	d.must("dns " + hostFromDevice)
	provision(d, map[string]string{
		"code":    "S01", // set, and checked against the Thing that signs in
		"prefix":  "sensor.S01",
		"servers": "tls://" + serverName + ":" + strconv.Itoa(a.s.port),
		"ca":      ca,
	})
	mustBootstrap(d, f, ca)
	first, enrolls := f.state()
	if enrolls != 1 || first == "" {
		t.Fatalf("after the first bootstrap: %d enrollments, key %q", enrolls, first)
	}
	if r := d.must("hasseed"); r != "yes" {
		t.Fatalf("hasseed %s after enrolling a device-held key", r)
	}
	d.must("start")
	publishes(t, d, peer, "sensor.S01")

	// Again, as the next boot would: the key the platform has is this
	// device's, so nothing is enrolled.
	mustBootstrap(d, f, ca)
	if key, n := f.state(); n != 1 || key != first {
		t.Fatalf("the second bootstrap enrolled again: %d enrollments, key %q (was %q)", n, key, first)
	}

	// Revoked: the platform has no key, so the device makes a new one.
	f.revoke()
	mustBootstrap(d, f, ca)
	second, n := f.state()
	if n != 2 || second == "" || second == first {
		t.Fatalf("after revoking: %d enrollments, key %q (the dropped key was %q)", n, second, first)
	}
	d.must("start")
	publishes(t, d, peer, "sensor.S01")
}

// What the bootstrap refuses, each saying why, with nothing stored. No NATS
// server: the platform is all these need. A device-held identity's JWT is
// signed by an account no server trusts, which no case here gets as far as
// using.
func TestPlatformRefusals(t *testing.T) {
	startDNS(t, serverName)
	p := newPKI(t)
	key, _ := nkeys.CreateAccount()
	f := startPlatform(t, p, &account{t: t, key: key}, "S01", "sensor.S01")
	ca := string(p.ca.certPEM)

	d := bootDevice(t)
	d.checkSockets()
	d.must("dns " + hostFromDevice)

	wantRefused(d, bootstrap(d, strings.Replace(f.url, "https://", "http://", 1), f.identity, f.password, ca),
		"must start https://")
	wantRefused(d, bootstrap(d, f.url, f.identity, "", ca), "email and password are both needed")
	wantRefused(d, bootstrap(d, f.url, f.identity, "wrong", ca), "refused the Thing's email or password")
	// Without the CA, the certificate bundle, which has never heard of the
	// run's CA.
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ""), "could not be reached")

	// A platform-held identity with no credential.
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ca), "has no credential on the platform")

	// A code set on the device that is not the Thing's.
	d.must("nvs code " + b64("S99"))
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ca), "not the code of the Thing that signed in")
	d.must("nvsclear")

	// Device-held, and the platform has a key this device has no seed for.
	other, _ := nkeys.CreateUser()
	otherPub, _ := other.PublicKey()
	f.mu.Lock()
	f.deviceKey = true
	f.publicKey = otherPub
	f.mu.Unlock()
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ca), "this device has no seed for it")

	// An admin enrolls a key while the device enrolls its own: 409.
	f.revoke()
	f.mu.Lock()
	f.conflict = true
	f.mu.Unlock()
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ca), "has another key enrolled for this Thing")
	if r := d.must("hasseed"); r != "yes" {
		t.Fatalf("hasseed %s: the seed is written before it is enrolled", r)
	}

	// The device has a seed, and the platform holds another key.
	f.mu.Lock()
	f.publicKey = otherPub
	f.mu.Unlock()
	wantRefused(d, bootstrap(d, f.url, f.identity, f.password, ca), "has another key enrolled for this Thing")

	// Nothing above stored a credential.
	if r := d.do("start"); !strings.HasPrefix(r, "@err") {
		t.Fatalf("start after refusals: %s", r)
	}
}

// The server refuses a credential that was good: here its JWT expires, as a
// revoked or re-signed one would be refused. The library says so with
// on_auth_refused, on the connection that ends and on each refused retry,
// and set_creds() hands the client a new one without a restart. This is
// what the ESPHome component's sign-in again is built on.
func TestCredsReplaced(t *testing.T) {
	startDNS(t, serverName)
	p := newPKI(t)
	a := startOperatorServer(t, p)
	_, peerJWT, peerSeed, _ := a.user()
	peer := a.s.peer(t, nats.UserJWTAndSeed(peerJWT, string(peerSeed)))

	// A credential that expires soon after the device connects.
	u, _ := nkeys.CreateUser()
	pub, _ := u.PublicKey()
	seed, _ := u.Seed()
	c := thingClaims(pub, "S01", "sensor.S01")
	c.Expires = time.Now().Add(20 * time.Second).Unix()
	shortJWT, err := c.Encode(a.key)
	if err != nil {
		t.Fatal(err)
	}
	short, err := jwt.FormatUserConfig(shortJWT, seed)
	if err != nil {
		t.Fatal(err)
	}

	d := bootDevice(t)
	d.must("dns " + hostFromDevice)
	provision(d, map[string]string{
		"creds":   string(short),
		"code":    "S01",
		"prefix":  "sensor.S01",
		"servers": "tls://" + serverName + ":" + strconv.Itoa(a.s.port),
		"ca":      string(p.ca.certPEM),
	})
	d.must("start")
	d.event("connected", 30*time.Second)
	d.event("authrefused", 40*time.Second)

	// A new credential, for another key, as the platform gives after a
	// revoke. The client takes it at its next attempt.
	d.must("creds " + b64(string(a.thing("S01", "sensor.S01"))))
	d.event("connected", 60*time.Second)
	publishes(t, d, peer, "sensor.S01")

	// Not a .creds file: refused, and the working one stays.
	if r := d.do("creds " + b64("not a creds file")); !strings.HasPrefix(r, "@err") {
		t.Fatalf("creds with garbage: %s", r)
	}
	publishes(t, d, peer, "sensor.S01")
}
