package main

import (
	"archive/zip"
	"bytes"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func installOK(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

// Non-executable test data, with just enough header information to distinguish
// a package for the correct platform from an accidental desktop build.
func installFixture(tag byte) programs {
	p := programs{}
	for _, n := range programNames {
		switch {
		case strings.HasSuffix(n, ".sh"):
			p[n] = []byte("#!/system/bin/sh\n#" + string(tag) + "\n")
		case strings.HasSuffix(n, ".jpg"):
			p[n] = []byte{0xff, 0xd8, tag, 0xff, 0xd9}
		default:
			b := make([]byte, 64)
			copy(b, "\x7fELF\x02\x01\x01")
			b[16], b[18], b[63] = 3, 183, tag
			p[n] = b
		}
	}
	return p
}

func installZip(t *testing.T, tag byte, change func(*zip.FileHeader, []byte) []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := zip.NewWriter(&buf)
	data := installFixture(tag)
	for _, name := range programNames {
		h := &zip.FileHeader{Name: name, Method: zip.Deflate}
		h.SetMode(0644)
		b := data[name]
		if change != nil {
			b = change(h, b)
		}
		if b == nil {
			continue
		}
		f, err := w.CreateHeader(h)
		installOK(t, err)
		_, err = f.Write(b)
		installOK(t, err)
	}
	installOK(t, w.Close())
	return buf.Bytes()
}

func installData(t *testing.T, path string, b []byte) string {
	t.Helper()
	installOK(t, os.WriteFile(path, b, 0600))
	return path
}

func installApp(t *testing.T) string {
	t.Helper()
	dir := t.TempDir()
	archive := installData(t, filepath.Join(t.TempDir(), "core.zip"), installZip(t, 'A', nil))
	installOK(t, bootstrap(dir, archive, "0.3.35"))
	return dir
}

func checkInstalled(t *testing.T, dir, active, old string, tag byte) {
	t.Helper()
	v, prev, err := installed(dir)
	installOK(t, err)
	if v != active || prev != old {
		t.Fatalf("got %s (previous %s), wanted %s (previous %s)", v, prev, active, old)
	}
	for n, want := range installFixture(tag) {
		path := filepath.Join(dir, n)
		got, err := os.ReadFile(path)
		installOK(t, err)
		if !bytes.Equal(got, want) {
			t.Fatalf("incorrect payload %q", n)
		}
		info, err := os.Stat(path)
		installOK(t, err)
		if runtime.GOOS != "windows" && info.Mode().Perm() != programMode(n) {
			t.Fatalf("bad permissions %q %v", n, info.Mode())
		}
	}
	if _, err := os.Lstat(filepath.Join(dir, journal)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("stale guard: %v", err)
	}
}

func TestInstallRollbackPreserveUserFiles(t *testing.T) {
	dir := installApp(t)
	data := []string{"course.txt", "settings.json", "records.dat", "flights/flight.dat", "recordings/log.txt"}
	for _, n := range data {
		path := filepath.Join(dir, n)
		installOK(t, os.MkdirAll(filepath.Dir(path), 0700))
		installData(t, path, []byte(n))
	}
	checkInstalled(t, dir, "0.3.35", noCore, 'A')
	archive := installData(t, filepath.Join(t.TempDir(), "core.zip"), installZip(t, 'B', nil))
	installOK(t, install(dir, archive, "0.3.36"))
	checkInstalled(t, dir, "0.3.36", "0.3.35", 'B')
	for _, v := range []string{"0.3.36", "0.3.35", "invalid", noCore} {
		if install(dir, archive, v) == nil {
			t.Fatalf("accepted invalid target %q", v)
		}
	}
	installOK(t, installBytes(dir, installZip(t, 'C', nil), "0.3.37"))
	checkInstalled(t, dir, "0.3.37", "0.3.36", 'C')
	installOK(t, rollback(dir))
	checkInstalled(t, dir, "0.3.36", noCore, 'B')
	if !errors.Is(rollback(dir), errNoRollback) {
		t.Fatal("rollback must not roll forward")
	}
	for _, n := range data {
		got, err := os.ReadFile(filepath.Join(dir, n))
		installOK(t, err)
		if string(got) != n {
			t.Fatalf("changed %q", n)
		}
	}
}

func TestRefuseUnmanagedCore(t *testing.T) {
	archive := installData(t, filepath.Join(t.TempDir(), "core.zip"), installZip(t, 'A', nil))
	for _, v := range []string{"", "0.0.0\n", "0.3.35", "0.3.35\r\n", "FULL\n"} {
		dir := t.TempDir()
		p := installData(t, filepath.Join(dir, "ghostgates"), []byte("other edition"))
		if v != "" {
			installData(t, filepath.Join(dir, marker), []byte(v))
		}
		if install(dir, archive, "0.3.36") == nil || bootstrap(dir, archive, "0.3.36") == nil || rollback(dir) == nil {
			t.Fatal("accepted unmanaged application")
		}
		if _, _, err := installed(dir); err == nil {
			t.Fatal("listed unmanaged application")
		}
		got, err := os.ReadFile(p)
		installOK(t, err)
		if string(got) != "other edition" {
			t.Fatal("replaced unmanaged application")
		}
	}
}

func TestStaleOrDamagedBackup(t *testing.T) {
	for _, kind := range []string{"newer companion", "older companion", "damaged"} {
		t.Run(kind, func(t *testing.T) {
			dir := installApp(t)
			installOK(t, installBytes(dir, installZip(t, 'B', nil), "0.3.36"))
			switch kind {
			case "newer companion":
				installData(t, filepath.Join(dir, marker), []byte("0.3.37\n"))
			case "older companion":
				installData(t, filepath.Join(dir, marker), []byte("0.3.34\n"))
			case "damaged":
				installData(t, filepath.Join(dir, previous, "g3cap"), installFixture('X')["g3cap"])
			}
			if _, prev, err := installed(dir); err != nil || prev != noCore || !errors.Is(rollback(dir), errNoRollback) {
				t.Fatal("offered an invalid rollback")
			}
		})
	}
}

func TestRejectUnsafeCoreZip(t *testing.T) {
	dir := installApp(t)
	for _, kind := range []string{"traversal", "absolute", "duplicate", "unknown", "missing", "symlink", "malformed", "wrong architecture", "invalid script", "oversized", "oversized archive", "crc"} {
		t.Run(kind, func(t *testing.T) {
			data := installZip(t, 'B', func(h *zip.FileHeader, b []byte) []byte {
				if kind == "invalid script" && h.Name == "g3vid.sh" {
					return []byte("#!/bin/sh\n")
				}
				if h.Name != "ghostgates" {
					return b
				}
				switch kind {
				case "traversal":
					h.Name = "../ghostgates"
				case "absolute":
					h.Name = "/ghostgates"
				case "duplicate":
					h.Name = "g3cap"
				case "unknown":
					h.Name = "settings.json"
				case "missing":
					return nil
				case "symlink":
					h.SetMode(os.ModeSymlink | 0777)
				case "malformed":
					return []byte("x")
				case "wrong architecture":
					b[18] = 62
				case "oversized":
					return append(b, make([]byte, unpackLimit)...)
				}
				return b
			})
			if kind == "oversized archive" {
				data = append(data, make([]byte, 12<<20)...)
			}
			if kind == "crc" {
				// Flip the first central directory checksum without damaging the ZIP structure.
				first := bytes.Index(data, []byte("PK\x01\x02"))
				if first < 0 {
					t.Fatal("missing directory")
				}
				data[first+16] ^= 1
			}
			if !errors.Is(installBytes(dir, data, "0.3.36"), errInvalidPackage) {
				t.Fatal("unsafe package accepted")
			}
			checkInstalled(t, dir, "0.3.35", noCore, 'A')
		})
	}
}

func TestRejectSymlinksAndUnrelatedContents(t *testing.T) {
	for _, name := range []string{"g3cap", marker, previous, pending, pending + "/unrelated.txt", previous + "/unrelated.txt"} {
		t.Run(name, func(t *testing.T) {
			dir := installApp(t)
			path := filepath.Join(dir, name)
			var want []byte
			if strings.HasSuffix(name, ".txt") {
				installOK(t, os.Mkdir(filepath.Dir(path), 0700))
				want = []byte("keep")
				installData(t, path, want)
			} else {
				target := t.TempDir()
				if name == marker || name == "g3cap" {
					var err error
					want, err = os.ReadFile(path)
					installOK(t, err)
					installOK(t, os.Remove(path))
					target = installData(t, filepath.Join(target, name), want)
				}
				if err := os.Symlink(target, path); err != nil {
					t.Skip(err)
				}
			}
			if installBytes(dir, installZip(t, 'B', nil), "0.3.36") == nil {
				t.Fatal("unexpectedly succeeded")
			}
			if want != nil {
				b, err := os.ReadFile(path)
				installOK(t, err)
				if !bytes.Equal(b, want) {
					t.Fatal("overwrote unexpected file")
				}
			} else if i, err := os.Lstat(path); err != nil || i.Mode()&os.ModeSymlink == 0 {
				t.Fatal("modified symlink")
			}
		})
	}
}

func TestInterruptedCoreInstall(t *testing.T) {
	for _, stage := range []string{"bootstrap", "partial", "before marker", "after marker", "after rotation", "during rollback", "after rollback"} {
		t.Run(stage, func(t *testing.T) {
			dir := t.TempDir()
			target := "0.3.36"
			next := installFixture('B')
			if stage != "bootstrap" {
				dir = installApp(t)
			}
			if strings.HasSuffix(stage, "rollback") {
				installOK(t, installBytes(dir, installZip(t, 'B', nil), "0.3.36"))
				target = "0.3.35"
				next = installFixture('A')
			}
			s, from, err := openStore(dir)
			installOK(t, err)
			installOK(t, s.prepare(from, target, next))
			for i, n := range programNames {
				installOK(t, s.Rename(pending+"/"+n+".new", n))
				if i == 2 && (stage == "bootstrap" || stage == "partial" || stage == "during rollback") {
					break
				}
			}
			if strings.HasPrefix(stage, "after") {
				installOK(t, s.Rename(pending+"/version.new", marker))
			}
			if stage == "after rotation" {
				installOK(t, s.Rename(pending, previous))
			}
			installOK(t, s.Close())
			// Re-open the store, as on the next invocation after power loss.
			switch stage {
			case "bootstrap":
				if _, _, err := installed(dir); !errors.Is(err, errNoCore) {
					t.Fatalf("got %v", err)
				}
				if entries, e := os.ReadDir(dir); e != nil || len(entries) > 0 {
					t.Fatal("left a partial bootstrap behind")
				}
			case "after marker", "after rotation", "during rollback":
				checkInstalled(t, dir, "0.3.36", "0.3.35", 'B')
			default:
				checkInstalled(t, dir, "0.3.35", noCore, 'A')
			}
		})
	}
}

func TestDamagedTransactionRetainsLaunchGuard(t *testing.T) {
	dir := installApp(t)
	s, from, err := openStore(dir)
	installOK(t, err)
	installOK(t, s.prepare(from, "0.3.36", installFixture('B')))
	installOK(t, s.Rename(pending+"/g3cap.new", "g3cap"))
	installOK(t, s.Close())
	path := filepath.Join(dir, pending, "g3cap")
	installData(t, path, installFixture('X')["g3cap"])
	if _, _, err := installed(dir); !errors.Is(err, errRecovery) {
		t.Fatal("accepted a damaged transaction")
	}
	if _, err := os.Stat(filepath.Join(dir, journal)); err != nil {
		t.Fatal("launch guard was removed")
	}
	installData(t, path, installFixture('A')["g3cap"])
	checkInstalled(t, dir, "0.3.35", noCore, 'A')
}

func TestExternalCorePackage(t *testing.T) {
	path := os.Getenv("GG_TEST_CORE_ZIP")
	if path == "" {
		t.Skip("set GG_TEST_CORE_ZIP to test an external release package")
	}
	dir := installApp(t)
	installOK(t, install(dir, path, "0.3.36"))
	installOK(t, rollback(dir))
	checkInstalled(t, dir, "0.3.35", noCore, 'A')
}
