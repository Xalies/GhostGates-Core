package main

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"strconv"
	"strings"
)

const maxPackage int64 = 12 << 20
const maxManifest int64 = 4096

// The trusted key is taken from the release certificate at build time, never
// from an update. Core and its updater are bootstrapped by a signed companion.
var pinnedSPKI string

type manifest struct {
	version string
	size    int64
	digest  [sha256.Size]byte
}

var invalidSignature = errors.New("Core update signature check failed.")

func verify(data []byte, key string) (m manifest, err error) {
	if int64(len(data)) > maxManifest {
		return m, invalidSignature
	}
	parts := strings.Split(string(data), "\n")
	if len(parts) != 6 || parts[0] != "GhostGates-Core-v1" || parts[5] != "" || !validVersion(parts[1]) {
		return m, invalidSignature
	}
	size, e := strconv.ParseInt(parts[2], 10, 64)
	if e != nil || size <= 0 || size > maxPackage || strconv.FormatInt(size, 10) != parts[2] {
		return m, invalidSignature
	}
	digest, e := hex.DecodeString(parts[3])
	if e != nil || len(digest) != sha256.Size || hex.EncodeToString(digest) != parts[3] {
		return m, invalidSignature
	}
	sig, e := base64.StdEncoding.Strict().DecodeString(parts[4])
	if e != nil || base64.StdEncoding.EncodeToString(sig) != parts[4] {
		return m, invalidSignature
	}
	der, e := base64.StdEncoding.DecodeString(key)
	if e != nil || len(der) == 0 {
		return m, invalidSignature
	}
	pub, e := x509.ParsePKIXPublicKey(der)
	if e != nil {
		return m, invalidSignature
	}
	sum := sha256.Sum256(data[:len(data)-len(parts[4])-1])
	switch k := pub.(type) {
	case *rsa.PublicKey:
		if k.N.BitLen() < 2048 || rsa.VerifyPKCS1v15(k, crypto.SHA256, sum[:], sig) != nil {
			return m, invalidSignature
		}
	case *ecdsa.PublicKey:
		if k.Curve.Params().BitSize < 256 || !ecdsa.VerifyASN1(k, sum[:], sig) {
			return m, invalidSignature
		}
	default:
		return m, invalidSignature
	}
	m.version = parts[1]
	m.size = size
	copy(m.digest[:], digest)
	return m, nil
}
func (m manifest) matches(data []byte) bool {
	sum := sha256.Sum256(data)
	return int64(len(data)) == m.size && bytes.Equal(sum[:], m.digest[:])
}
