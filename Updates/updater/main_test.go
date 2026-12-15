package main

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// Ephemeral test keys only. The real signing key never reaches the updater.
func testSigningKey(t *testing.T) crypto.Signer {
	t.Helper()
	k, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	installOK(t, err)
	return k
}

func signedHeader(t *testing.T, signer crypto.Signer, header string) (string, []byte) {
	t.Helper()
	der, err := x509.MarshalPKIXPublicKey(signer.Public())
	installOK(t, err)
	sum := sha256.Sum256([]byte(header))
	sig, err := signer.Sign(rand.Reader, sum[:], crypto.SHA256)
	installOK(t, err)
	return base64.StdEncoding.EncodeToString(der), []byte(header + base64.StdEncoding.EncodeToString(sig) + "\n")
}

type testRelease struct {
	key, version      string
	metadata, payload []byte
}

func makeRelease(t *testing.T, signer crypto.Signer, version string, data []byte) testRelease {
	t.Helper()
	header := fmt.Sprintf("GhostGates-Core-v1\n%s\n%d\n%x\n", version, len(data), sha256.Sum256(data))
	key, metadata := signedHeader(t, signer, header)
	return testRelease{key, version, metadata, data}
}

// Exercise the real check, download, offline install and rollback against a
// local release, including the same disk cache used by separate CLI calls.
func testUpdateFlow(t *testing.T, r testRelease) {
	t.Helper()
	dir, cache := installApp(t), filepath.Join(t.TempDir(), "cache")
	user := installData(t, filepath.Join(dir, "course.txt"), []byte("saved course"))
	manifestURL := "https://github.com/Xalies/GhostGates-Core/releases/latest/download/core-update.txt"
	zipURL := fmt.Sprintf("https://github.com/Xalies/GhostGates-Core/releases/download/v%s/GhostGates-Core-Goggles-%s.zip", r.version, r.version)
	var requests []string
	fetch := func(target string, limit int64) ([]byte, error) {
		requests = append(requests, target)
		switch {
		case target == manifestURL && limit == 4096:
			return r.metadata, nil
		case target == zipURL && limit == int64(len(r.payload)):
			return r.payload, nil
		}
		t.Fatalf("unexpected download %q (%d bytes)", target, limit)
		return nil, nil
	}
	step := func(action, v, other string, network fetchFunc) {
		t.Helper()
		a, b, err := run(dir, cache, action, r.key, network)
		if err != nil || a != v || b != other {
			t.Fatalf("%s got (%q, %q, %v), want (%q, %q, nil)", action, a, b, err, v, other)
		}
	}
	step("status", "0.3.35", noCore, nil)
	step("check", "0.3.35", r.version, fetch)
	if len(requests) != 1 || requests[0] != manifestURL {
		t.Fatalf("unexpected check: %v", requests)
	}
	if _, err := os.Stat(filepath.Join(cache, archive)); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("check should not stage a package")
	}
	step("download", "0.3.35", r.version, fetch)
	if len(requests) != 3 || requests[1] != manifestURL || requests[2] != zipURL {
		t.Fatalf("unexpected download: %v", requests)
	}
	for name, want := range map[string][]byte{checked: r.metadata, archive: r.payload} {
		path := filepath.Join(cache, name)
		got, err := os.ReadFile(path)
		installOK(t, err)
		info, err := os.Stat(path)
		installOK(t, err)
		if !bytes.Equal(got, want) || info.Mode().Perm() != 0600 {
			t.Fatalf("incorrect cached file %q", name)
		}
	}
	checkInstalled(t, dir, "0.3.35", noCore, 'A')
	step("install", r.version, "0.3.35", nil)
	step("status", r.version, "0.3.35", nil)
	if files, err := os.ReadDir(cache); err != nil || len(files) != 0 {
		t.Fatalf("cache after install: %v, %v", files, err)
	}
	payload, err := readPackage(r.payload)
	installOK(t, err)
	for name, want := range payload {
		got, err := os.ReadFile(filepath.Join(dir, name))
		installOK(t, err)
		if !bytes.Equal(got, want) {
			t.Fatalf("different content for %q", name)
		}
	}
	step("rollback", "0.3.35", noCore, nil)
	checkInstalled(t, dir, "0.3.35", noCore, 'A')
	if data, err := os.ReadFile(user); err != nil || string(data) != "saved course" {
		t.Fatal("course was changed")
	}
}

func TestCoreUpdateFlow(t *testing.T) {
	testUpdateFlow(t, makeRelease(t, testSigningKey(t), "0.3.36", installZip(t, 'B', nil)))
}

func TestCoreSigningToolInterop(t *testing.T) {
	dir := os.Getenv("CORE_TEST_FIXTURE")
	if dir == "" {
		t.Skip("set CORE_TEST_FIXTURE to a signed release with core-public.der and dist/")
	}
	read := func(name string) []byte {
		b, err := os.ReadFile(filepath.Join(dir, name))
		installOK(t, err)
		return b
	}
	key := base64.StdEncoding.EncodeToString(read("core-public.der"))
	meta := read("dist/core-update.txt")
	m, err := verify(meta, key)
	installOK(t, err)
	testUpdateFlow(t, testRelease{key, m.version, meta, read("dist/GhostGates-Core-Goggles-" + m.version + ".zip")})
}

func TestCoreRequiresConfirmedRelease(t *testing.T) {
	signer := testSigningKey(t)
	r := makeRelease(t, signer, "0.3.36", installZip(t, 'B', nil))
	other := makeRelease(t, signer, "0.3.36", installZip(t, 'C', nil))
	offline := errors.New("offline")
	for _, kind := range []string{
		"no check", "no download", "already current", "older", "changed version", "changed package",
		"bad download", "bad cached zip", "bad cached manifest", "failed recheck", "failed retry",
		"wrong pin", "invalid signed zip", "rollback clears cache", "invalid check signature",
	} {
		t.Run(kind, func(t *testing.T) {
			dir, cache := installApp(t), filepath.Join(t.TempDir(), "cache")
			source := r
			key := r.key
			downloads, wantDownloads := 0, 0
			var netErr error
			fetch := func(target string, _ int64) ([]byte, error) {
				if netErr != nil {
					return nil, netErr
				}
				if target == latest {
					return source.metadata, nil
				}
				downloads++
				return source.payload, nil
			}
			step := func(action string, want error) {
				t.Helper()
				_, _, err := run(dir, cache, action, key, fetch)
				if !errors.Is(err, want) {
					t.Fatalf("%s returned %v, want %v", action, err, want)
				}
			}
			switch kind {
			case "invalid check signature":
				key = makeRelease(t, testSigningKey(t), r.version, r.payload).key
				step("check", invalidSignature)
				step("download", invalidSignature)
			case "no check":
				step("download", changed)
			case "no download":
				step("check", nil)
				step("install", invalidDownload)
			case "already current", "older":
				v := "0.3.35"
				if kind == "older" {
					v = "0.3.34"
				}
				source = makeRelease(t, signer, v, r.payload)
				step("check", nil)
				step("download", changed)
			case "changed version", "changed package":
				step("check", nil)
				source = other
				if kind == "changed version" {
					source = makeRelease(t, signer, "0.3.37", r.payload)
				}
				step("download", changed)
			case "bad download":
				wantDownloads = 1
				step("check", nil)
				source.payload = other.payload
				step("download", invalidDownload)
				step("install", invalidDownload)
			case "invalid signed zip":
				wantDownloads = 1
				source = makeRelease(t, signer, r.version, []byte("not a ZIP archive"))
				step("check", nil)
				step("download", nil)
				step("install", errInvalidPackage)
			default:
				wantDownloads = 1
				step("check", nil)
				step("download", nil)
				switch kind {
				case "bad cached zip":
					installData(t, filepath.Join(cache, archive), other.payload)
					step("install", invalidDownload)
				case "bad cached manifest":
					installData(t, filepath.Join(cache, checked), bytes.Replace(r.metadata, []byte("0.3.36"), []byte("0.3.37"), 1))
					step("install", invalidSignature)
				case "wrong pin":
					key = makeRelease(t, testSigningKey(t), r.version, r.payload).key
					step("install", invalidSignature)
				case "failed recheck":
					netErr = offline
					step("check", offline)
					step("install", changed)
				case "failed retry":
					netErr = offline
					step("download", offline)
					step("install", invalidDownload)
				case "rollback clears cache":
					step("rollback", errNoRollback)
					step("install", changed)
				default:
					t.Fatal("unknown test case")
				}
			}
			if downloads != wantDownloads {
				t.Fatalf("downloaded %d times, want %d", downloads, wantDownloads)
			}
			if _, err := os.Stat(filepath.Join(cache, archive)); !errors.Is(err, os.ErrNotExist) {
				t.Fatal("left a stale package")
			}
			checkInstalled(t, dir, "0.3.35", noCore, 'A')
		})
	}
}

func TestCompanionUpgradeAfterDownload(t *testing.T) {
	dir, cache := installApp(t), filepath.Join(t.TempDir(), "cache")
	r := makeRelease(t, testSigningKey(t), "0.3.36", installZip(t, 'B', nil))
	fetch := func(target string, _ int64) ([]byte, error) {
		if target == latest {
			return r.metadata, nil
		}
		return r.payload, nil
	}
	for _, action := range []string{"check", "download"} {
		_, _, err := run(dir, cache, action, r.key, fetch)
		installOK(t, err)
	}
	// Simulate a companion deploying a newer build between the two commands.
	installOK(t, installBytes(dir, installZip(t, 'C', nil), "0.3.37"))
	if _, _, err := run(dir, cache, "install", r.key, nil); err == nil {
		t.Fatal("installed an older release over a new baseline")
	}
	checkInstalled(t, dir, "0.3.37", "0.3.35", 'C')
}

func TestCoreStoreGuards(t *testing.T) {
	dir, cache := installApp(t), filepath.Join(t.TempDir(), "cache")
	_, unlock, err := openCache(cache)
	installOK(t, err)
	_, _, err = run(dir, cache, "status", "", nil)
	unlock()
	if !errors.Is(err, busy) {
		t.Fatal("concurrent updater was allowed")
	}
	if _, _, err = run(t.TempDir(), cache, "check", "", nil); !errors.Is(err, errNoCore) {
		t.Fatal("unmanaged install was accepted")
	}
	if _, _, err = run(dir, cache, "unknown", "", nil); err == nil {
		t.Fatal("unknown command was accepted")
	}
	link := filepath.Join(t.TempDir(), "symlink")
	installOK(t, os.Symlink(cache, link))
	if _, _, err = run(dir, link, "status", "", nil); !errors.Is(err, errStorage) {
		t.Fatal("cache symlink was followed")
	}
	installOK(t, os.Chmod(cache, 0755))
	if _, _, err = run(dir, cache, "status", "", nil); !errors.Is(err, errStorage) {
		t.Fatal("unsafe cache was accepted")
	}
}

func TestReleaseManifest(t *testing.T) {
	key := testSigningKey(t)
	rsaKey, err := rsa.GenerateKey(rand.Reader, 2048)
	installOK(t, err)
	for _, k := range []crypto.Signer{key, rsaKey} {
		r := makeRelease(t, k, "0.10.1", []byte("hello"))
		m, err := verify(r.metadata, r.key)
		installOK(t, err)
		if m.version != r.version || !m.matches(r.payload) || m.matches([]byte("hell")) || m.matches([]byte("Hello")) {
			t.Fatal("bad digest or size validation")
		}
		for _, bad := range []string{"", "invalid!", "YWJj"} {
			if _, err := verify(r.metadata, bad); !errors.Is(err, invalidSignature) {
				t.Fatal("accepted invalid public key")
			}
		}
		for _, bad := range [][]byte{
			bytes.Replace(r.metadata, []byte(r.version), []byte("0.10.2"), 1),
			r.metadata[:len(r.metadata)-1],
			append(bytes.Clone(r.metadata[:len(r.metadata)-2]), '!', '\n'),
		} {
			if _, err := verify(bad, r.key); !errors.Is(err, invalidSignature) {
				t.Fatal("accepted invalid signature")
			}
		}
	}
	h := fmt.Sprintf("%x", sha256.Sum256([]byte("hello")))
	for _, header := range []string{
		"GhostGates-v1\n0.3.36\n5\n" + h + "\n",
		"GhostGates-Core-v1\n0.3.36\n05\n" + h + "\n",
		"GhostGates-Core-v1\n0.3.36\n0\n" + h + "\n",
		"GhostGates-Core-v1\n0.3.36\n12582913\n" + h + "\n",
		"GhostGates-Core-v1\n0.3.36\n5\n" + strings.ToUpper(h) + "\n",
		"GhostGates-Core-v1\n0.3.36\n5\n" + h[:62] + "\n",
		"GhostGates-Core-v1\n0.3.36\n5\n" + h + "\nextra\n",
		strings.Repeat("x", 4097),
	} {
		pin, data := signedHeader(t, key, header)
		if _, err := verify(data, pin); !errors.Is(err, invalidSignature) {
			t.Fatal("accepted noncanonical signed manifest")
		}
	}
	for _, v := range []string{"0.0.0", "0.3", "0.3.02", "1.100.0", "1.1.100", "1000000000.1.1", "v1.2.3", "1.2.3-beta", "../1.2.3"} {
		if validVersion(v) {
			t.Fatalf("bad version %q", v)
		}
	}
	if compareVersions("0.9.99", "0.10.0") >= 0 || compareVersions("1.0.0", "0.99.99") <= 0 || compareVersions("1.0.0", "1.0.0") != 0 {
		t.Fatal("incorrect version order")
	}
}

// No real socket is opened. The HTTP client's redirect checks are preserved.
type testRoundTrip func(*http.Request) (*http.Response, error)

func (tr testRoundTrip) RoundTrip(req *http.Request) (*http.Response, error) { return tr(req) }

func TestReleaseTransport(t *testing.T) {
	for _, dns := range [][]string{{"localhost"}, {"::1"}, {"0.0.0.0"}, {"127.0.0.1"}, {"224.1.2.3"}, {"1.1.1.1", "2.2.2.2", "3.3.3.3", "4.4.4.4"}} {
		if _, err := client(dns); err == nil {
			t.Fatalf("accepted bad DNS %v", dns)
		}
	}
	c, err := client([]string{"192.168.1.1"})
	installOK(t, err)
	cfg := c.Transport.(*http.Transport).TLSClientConfig
	if cfg.InsecureSkipVerify || cfg.MinVersion < tls.VersionTLS12 {
		t.Fatal("weak TLS configuration")
	}
	var redirect string
	calls := 0
	c.Transport = testRoundTrip(func(req *http.Request) (*http.Response, error) {
		calls++
		if req.Method != "GET" || req.Header.Get("Cache-Control") != "no-cache" {
			t.Fatal("incorrect release request")
		}
		if req.URL.Host == "github.com" {
			return &http.Response{StatusCode: 302, Header: http.Header{"Location": {redirect}}, Body: http.NoBody}, nil
		}
		if req.URL.Host != "release-assets.githubusercontent.com" {
			t.Fatal("sent request to untrusted destination")
		}
		return &http.Response{StatusCode: 200, Body: io.NopCloser(strings.NewReader("ok")), ContentLength: 2}, nil
	})
	redirect = "https://release-assets.githubusercontent.com/example?signed=private"
	if data, err := remote(c)(latest, 2); err != nil || string(data) != "ok" || calls != 2 {
		t.Fatalf("asset redirect failed: %v", err)
	}
	for _, bad := range []string{
		"http://github.com/Xalies/GhostGates-Core/releases/a", "https://github.com/other/project/releases/a",
		"https://github.com.evil.invalid/a", "https://user@objects.githubusercontent.com/a",
		"https://objects.githubusercontent.com:444/a", releases + "%2e%2e/outside",
	} {
		calls = 0
		redirect = bad
		if _, err := remote(c)(bad, 10); err == nil || calls != 0 {
			t.Fatal("accepted bad request")
		}
		if _, err := remote(c)(latest, 10); err == nil || calls != 1 {
			t.Fatal("accepted bad redirect")
		}
	}
	calls = 0
	redirect = latest
	if _, err := remote(c)(latest, 10); err == nil || calls > 6 {
		t.Fatal("did not stop redirect loop")
	}
}

func TestReleaseFetchErrors(t *testing.T) {
	c, err := client(nil)
	installOK(t, err)
	for _, tc := range []struct {
		status  int
		size    int64
		problem error
		want    string
	}{
		{404, 0, nil, "No compatible Core release"},
		{503, 0, nil, "unavailable"},
		{200, 6, nil, "too large"},
		{200, -1, nil, "Incomplete"},
		{0, 0, &net.DNSError{Err: "private"}, "DNS"},
		{0, 0, &tls.CertificateVerificationError{Err: errors.New("private")}, "HTTPS"},
		{0, 0, errors.New("private"), "Cannot reach"},
	} {
		c.Transport = testRoundTrip(func(*http.Request) (*http.Response, error) {
			if tc.problem != nil {
				return nil, tc.problem
			}
			return &http.Response{StatusCode: tc.status, ContentLength: tc.size, Body: io.NopCloser(strings.NewReader("longer"))}, nil
		})
		if _, err := remote(c)(latest, 5); err == nil || !strings.Contains(err.Error(), tc.want) || strings.Contains(err.Error(), "private") {
			t.Fatalf("wanted %q, got %v", tc.want, err)
		}
	}
}
