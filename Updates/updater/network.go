package main

import (
	"context"
	"crypto/tls"
	"errors"
	_ "golang.org/x/crypto/x509roots/fallback" // The goggles have no system CA bundle.
	"io"
	"net"
	"net/http"
	"net/url"
	"path"
	"strings"
	"time"
)

const releases = "https://github.com/Xalies/GhostGates-Core/releases/"
const latest = releases + "latest/download/core-update.txt"

func packageURL(v string) string {
	return releases + "download/v" + v + "/GhostGates-Core-Goggles-" + v + ".zip"
}
func permitted(u *url.URL) bool {
	if u.Scheme != "https" || u.User != nil || u.Port() != "" {
		return false
	}
	switch strings.ToLower(u.Hostname()) {
	case "github.com":
		return path.Clean(u.Path) == u.Path && strings.HasPrefix(strings.ToLower(u.Path), "/xalies/ghostgates-core/releases/")
	case "release-assets.githubusercontent.com", "objects.githubusercontent.com", "github-releases.githubusercontent.com":
		return true
	}
	return false
}

func client(servers []string) (*http.Client, error) {
	var addresses []string
	for _, s := range servers {
		ip := net.ParseIP(s)
		if ip == nil || ip.To4() == nil || ip.IsUnspecified() || ip.IsMulticast() || ip.IsLoopback() || len(addresses) >= 3 {
			return nil, errors.New("Invalid Wi-Fi DNS settings.")
		}
		addresses = append(addresses, net.JoinHostPort(ip.String(), "53"))
	}
	// Android's resolver can be unconfigured despite a valid DHCP lease.
	// Resolve through the lease. TLS still verifies GitHub's actual hostname.
	var dialers []*net.Dialer
	for _, dns := range addresses {
		r := &net.Resolver{PreferGo: true, Dial: func(ctx context.Context, network, _ string) (net.Conn, error) {
			d := net.Dialer{Timeout: 3 * time.Second}
			return d.DialContext(ctx, network, dns)
		}}
		dialers = append(dialers, &net.Dialer{Timeout: 8 * time.Second, Resolver: r})
	}
	if len(dialers) == 0 {
		dialers = append(dialers, &net.Dialer{Timeout: 8 * time.Second})
	}
	tr := &http.Transport{
		TLSClientConfig:     &tls.Config{MinVersion: tls.VersionTLS12},
		TLSHandshakeTimeout: 10 * time.Second, ResponseHeaderTimeout: 12 * time.Second,
		DisableCompression: true,
		DialContext: func(ctx context.Context, network, address string) (net.Conn, error) {
			var last error
			for _, d := range dialers {
				conn, err := d.DialContext(ctx, "tcp4", address)
				if err == nil {
					return conn, nil
				}
				last = err
			}
			return nil, last
		},
	}
	return &http.Client{Transport: tr, Timeout: 50 * time.Second, CheckRedirect: func(next *http.Request, via []*http.Request) error {
		if len(via) > 5 || !permitted(next.URL) {
			return errors.New("Unexpected release redirect.")
		}
		return nil
	}}, nil
}

type fetchFunc func(string, int64) ([]byte, error)

func remote(c *http.Client) fetchFunc {
	return func(target string, limit int64) ([]byte, error) {
		req, e := http.NewRequest("GET", target, nil)
		if e != nil || !permitted(req.URL) {
			return nil, errors.New("Invalid release address.")
		}
		req.Header.Set("User-Agent", "GhostGates-Core-Updater/1")
		req.Header.Set("Cache-Control", "no-cache")
		resp, e := c.Do(req)
		if e != nil {
			var cert *tls.CertificateVerificationError
			var dns *net.DNSError
			switch {
			case errors.As(e, &cert):
				return nil, errors.New("HTTPS verification failed. Check goggles date.")
			case errors.As(e, &dns):
				return nil, errors.New("Cannot resolve GitHub. Check Wi-Fi DNS.")
			default:
				return nil, errors.New("Cannot reach GitHub. Check Wi-Fi and try again.")
			}
		}
		defer resp.Body.Close()
		if resp.StatusCode == 404 && target == latest {
			return nil, errors.New("No compatible Core release published yet.")
		}
		if resp.StatusCode != http.StatusOK {
			return nil, errors.New("Core release unavailable. Try again later.")
		}
		if resp.ContentLength > limit {
			return nil, errors.New("Release download is too large.")
		}
		b, e := io.ReadAll(io.LimitReader(resp.Body, limit+1))
		if e != nil || int64(len(b)) > limit {
			return nil, errors.New("Incomplete or invalid release download.")
		}
		return b, nil
	}
}
