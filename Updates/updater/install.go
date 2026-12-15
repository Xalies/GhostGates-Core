package main

// The caller holds the updater lock, checks that AR is idle, and authenticates
// the archive before calling installBytes. Companions must not launch or deploy while
// core.installing exists. The last rename (core.version) is the commit point.
// Only program files move. Course data, settings and recordings stay in place.

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
)

const (
	noCore      = "0.0.0"
	marker      = "core.version"
	journal     = "core.installing"
	pending     = ".core-pending"
	previous    = ".core-previous"
	packedLimit = 12 << 20
	unpackLimit = 24 << 20
)

var programNames = [...]string{
	"ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap",
	"g3vidhook.so", "g3vid.sh", "ghostgates-avata-2.jpg",
}
var (
	errNoCore         = errors.New("Install Core from the companion app first")
	errInvalidPackage = errors.New("Invalid Core package")
	errStorage        = errors.New("Check goggles storage")
	errRecovery       = errors.New("Repair Core with the companion app")
	errNoRollback     = errors.New("No previous Core version")
)

type programs map[string][]byte

func programMode(name string) os.FileMode {
	switch name {
	case "ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap", "g3vidhook.so", "g3vid.sh":
		return 0755
	case "ghostgates-avata-2.jpg":
		return 0644
	}
	return 0
}

// Check the expected file types as well as the signature checked by the caller.
func validProgram(name string, b []byte) bool {
	switch {
	case strings.HasSuffix(name, ".sh"):
		return bytes.HasPrefix(b, []byte("#!/system/bin/sh\n")) && !bytes.ContainsAny(b, "\r\x00")
	case strings.HasSuffix(name, ".jpg"):
		return len(b) >= 4 && b[0] == 0xff && b[1] == 0xd8 && b[len(b)-2] == 0xff && b[len(b)-1] == 0xd9
	}
	if len(b) < 64 || string(b[:7]) != "\x7fELF\x02\x01\x01" || binary.LittleEndian.Uint16(b[18:]) != 183 {
		return false
	}
	kind := binary.LittleEndian.Uint16(b[16:])
	return kind == 3 || (kind == 2 && !strings.HasSuffix(name, ".so"))
}

// All sizes are bounded by the caller. Allocate only the stated size, then
// read through EOF to check for extra data and trigger ZIP CRC validation.
func readSized(r io.Reader, size int) ([]byte, bool) {
	b := make([]byte, size)
	if _, err := io.ReadFull(r, b); err != nil {
		return nil, false
	}
	var extra [1]byte
	_, err := io.ReadFull(r, extra[:])
	return b, err == io.EOF
}

func packageFile(path string) ([]byte, error) {
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() || info.Size() > packedLimit {
		return nil, errInvalidPackage
	}
	f, err := os.Open(path)
	if err != nil {
		return nil, errInvalidPackage
	}
	defer f.Close()
	if open, err := f.Stat(); err != nil || !os.SameFile(info, open) || open.Size() != info.Size() {
		return nil, errInvalidPackage
	}
	b, ok := readSized(f, int(info.Size()))
	if !ok {
		return nil, errInvalidPackage
	}
	return b, nil
}

func readPackage(data []byte) (programs, error) {
	if len(data) > packedLimit {
		return nil, errInvalidPackage
	}
	z, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
	if err != nil || len(z.File) != len(programNames) {
		return nil, errInvalidPackage
	}
	out := programs{}
	var remaining uint64 = unpackLimit
	for _, entry := range z.File {
		name := entry.Name
		if programMode(name) == 0 || out[name] != nil || !entry.Mode().IsRegular() ||
			entry.Flags&1 != 0 || (entry.Method != zip.Store && entry.Method != zip.Deflate) ||
			entry.UncompressedSize64 == 0 || entry.UncompressedSize64 > remaining {
			return nil, errInvalidPackage
		}
		reader, err := entry.Open()
		if err != nil {
			return nil, errInvalidPackage
		}
		b, ok := readSized(reader, int(entry.UncompressedSize64))
		closeErr := reader.Close()
		if !ok || closeErr != nil || !validProgram(name, b) {
			return nil, errInvalidPackage
		}
		out[name] = b
		remaining -= uint64(len(b))
	}
	return out, nil
}

// Never follow an existing program, receipt or transaction directory symlink.
// All names below the open root are fixed by this program.
type store struct{ *os.Root }

func (s store) exists(name string) bool {
	_, err := s.Lstat(name)
	return !errors.Is(err, os.ErrNotExist)
}

func (s store) directory(name string) bool {
	i, err := s.Lstat(name)
	return err == nil && i.IsDir()
}

func (s store) read(name string, limit int) ([]byte, error) {
	i, err := s.Lstat(name)
	if err != nil || !i.Mode().IsRegular() || i.Size() > int64(limit) {
		return nil, errRecovery
	}
	f, err := s.Open(name)
	if err != nil {
		return nil, errRecovery
	}
	defer f.Close()
	if opened, e := f.Stat(); e != nil || !os.SameFile(i, opened) {
		return nil, errRecovery
	}
	b, ok := readSized(f, int(i.Size()))
	if !ok {
		return nil, errRecovery
	}
	return b, nil
}

func (s store) version() (string, error) {
	if !s.exists(marker) {
		return noCore, nil
	}
	b, err := s.read(marker, 64)
	version := strings.TrimSuffix(string(b), "\n")
	if err != nil || !validVersion(version) || string(b) != version+"\n" {
		return "", errNoCore
	}
	return version, nil
}

func (s store) readPrograms(prefix string) (programs, error) {
	out := programs{}
	left := unpackLimit
	for _, name := range programNames {
		b, err := s.read(prefix+name, left)
		if err != nil || !validProgram(name, b) {
			return nil, errRecovery
		}
		out[name] = b
		left -= len(b)
	}
	return out, nil
}

func (s store) write(name string, b []byte, mode os.FileMode) error {
	f, err := s.OpenFile(name, os.O_CREATE|os.O_EXCL|os.O_WRONLY, mode)
	if err != nil {
		return errStorage
	}
	if _, err = f.Write(b); err == nil {
		err = f.Chmod(mode)
	}
	if err == nil {
		err = f.Sync()
	}
	if f.Close() != nil || err != nil {
		return errStorage
	}
	return nil
}

func (s store) syncDir(name string) error {
	if runtime.GOOS == "windows" { // Fixture tests on Windows. Target is Linux.
		return nil
	}
	f, err := s.Open(name)
	if err != nil {
		return errStorage
	}
	defer f.Close()
	if f.Sync() != nil {
		return errStorage
	}
	return nil
}

// Never recursively remove a directory containing unexpected data.
func (s store) contents(dir string) ([]string, error) {
	if !s.exists(dir) {
		return nil, nil
	}
	if !s.directory(dir) {
		return nil, errRecovery
	}
	f, err := s.Open(dir)
	if err != nil {
		return nil, errRecovery
	}
	defer f.Close()
	names, err := f.Readdirnames(-1)
	if err != nil {
		return nil, errRecovery
	}
	for _, n := range names {
		i, e := s.Lstat(dir + "/" + n)
		if e != nil || !i.Mode().IsRegular() || (programMode(strings.TrimSuffix(n, ".new")) == 0 &&
			n != "receipt" && n != "version.new" && n != "journal.new") {
			return nil, errRecovery
		}
	}
	return names, nil
}

func (s store) clean(dir string) error {
	names, err := s.contents(dir)
	if err != nil {
		return err
	}
	for _, n := range names {
		if s.Remove(dir+"/"+n) != nil {
			return errStorage
		}
	}
	if err = s.Remove(dir); err != nil && !errors.Is(err, os.ErrNotExist) {
		return errStorage
	}
	return nil
}

// Bind a local recovery copy to the exact update that created it. Never
// offer a stale rollback after a companion deploys another version.
func receipt(from, to string, p programs) []byte {
	h := sha256.New()
	fmt.Fprintf(h, "%s\n%s\n", from, to)
	for _, name := range programNames {
		fmt.Fprintf(h, "%x\n", sha256.Sum256(p[name]))
	}
	return []byte(fmt.Sprintf("Core1 %s %s %x\n", from, to, h.Sum(nil)))
}

func parseReceipt(b []byte) (from, to string, err error) {
	fields := strings.Split(string(b), " ")
	if len(fields) != 4 || fields[0] != "Core1" || (!validVersion(fields[1]) && fields[1] != noCore) ||
		!validVersion(fields[2]) || fields[1] == fields[2] || len(fields[3]) != 65 {
		return "", "", errRecovery
	}
	return fields[1], fields[2], nil
}

func (s store) backup(active string) (string, programs) {
	if !s.directory(previous) {
		return noCore, nil
	}
	b, err := s.read(previous+"/receipt", 160)
	from, to, parseErr := parseReceipt(b)
	if err != nil || parseErr != nil || from == noCore || to != active || compareVersions(from, to) >= 0 {
		return noCore, nil
	}
	p, err := s.readPrograms(previous + "/")
	if err != nil || !bytes.Equal(b, receipt(from, to, p)) {
		return noCore, nil
	}
	return from, p
}

// Link a recovery copy to a temporary name before replacing a program. This
// does not allocate another file's worth of space after an out-of-space error.
// The original recovery copy stays intact if power fails during restoration.
func (s store) restore(from, to string, record []byte) error {
	if _, err := s.contents(pending); err != nil {
		return errRecovery
	}
	for _, name := range programNames {
		i, err := s.Lstat(name)
		if !errors.Is(err, os.ErrNotExist) && (err != nil || !i.Mode().IsRegular()) {
			return errRecovery
		}
	}
	if from != noCore {
		old, err := s.readPrograms(pending + "/")
		if err != nil || !bytes.Equal(record, receipt(from, to, old)) {
			return errRecovery
		}
	} else {
		// Reconstruct the interrupted bootstrap from the still-staged and the
		// already-moved files. Never delete an unexpected live application.
		p := programs{}
		left := unpackLimit
		for _, name := range programNames {
			src := pending + "/" + name + ".new"
			if !s.exists(src) {
				src = name
			} else if s.exists(name) {
				return errRecovery
			}
			b, err := s.read(src, left)
			if err != nil {
				return errRecovery
			}
			p[name] = b
			left -= len(b)
		}
		if !bytes.Equal(record, receipt(from, to, p)) {
			return errRecovery
		}
	}
	for _, name := range programNames {
		if from == noCore {
			if s.exists(name) && s.Rename(name, pending+"/"+name+".new") != nil {
				return errRecovery
			}
			continue
		}
		src := pending + "/" + name
		if err := s.Remove(src + ".new"); err != nil && !errors.Is(err, os.ErrNotExist) {
			return errRecovery
		}
		if s.Link(src, src+".new") != nil || s.Rename(src+".new", name) != nil {
			return errRecovery
		}
	}
	return s.syncDir(".")
}

func (s store) recover() error {
	if !s.exists(journal) {
		return nil
	}
	b, err := s.read(journal, 160)
	from, to, parseErr := parseReceipt(b)
	active, versionErr := s.version()
	if err != nil || parseErr != nil || versionErr != nil {
		return errRecovery
	}
	if s.exists(pending) {
		if !s.directory(pending) {
			return errRecovery
		}
		staged, err := s.read(pending+"/receipt", 160)
		if err != nil || !bytes.Equal(staged, b) {
			return errRecovery
		}
	}
	switch active {
	case from: // Interrupted before the version rename. Roll back to the old set.
		if err = s.restore(from, to, b); err != nil {
			return err
		}
	case to: // The new set is committed. Finish backup rotation exactly once.
		if s.exists(pending) {
			if s.clean(previous) != nil {
				return errRecovery
			}
			if from != noCore && compareVersions(from, to) < 0 {
				if s.Rename(pending, previous) != nil {
					return errRecovery
				}
			}
		}
	default:
		return errRecovery
	}
	if s.syncDir(".") != nil || s.Remove(journal) != nil || s.syncDir(".") != nil {
		return errRecovery
	}
	return s.clean(pending)
}

func (s store) prepare(from, to string, next programs) error {
	var old programs
	var err error
	if from == noCore {
		for _, name := range programNames {
			if s.exists(name) {
				return errNoCore
			}
		}
	} else if old, err = s.readPrograms(""); err != nil {
		return err
	}
	if _, err = s.contents(previous); err != nil {
		return err
	}
	if err = s.clean(pending); err != nil {
		return err
	}
	if s.Mkdir(pending, 0700) != nil {
		return errStorage
	}
	for _, name := range programNames {
		if old != nil && s.write(pending+"/"+name, old[name], programMode(name)) != nil {
			return errStorage
		}
		if s.write(pending+"/"+name+".new", next[name], programMode(name)) != nil {
			return errStorage
		}
	}
	if old == nil {
		old = next
	}
	b := receipt(from, to, old)
	if s.write(pending+"/receipt", b, 0600) != nil ||
		s.write(pending+"/version.new", []byte(to+"\n"), 0644) != nil ||
		s.write(pending+"/journal.new", b, 0600) != nil ||
		s.syncDir(pending) != nil || s.syncDir(".") != nil {
		return errStorage
	}
	if s.Rename(pending+"/journal.new", journal) != nil || s.syncDir(".") != nil {
		return errStorage
	}
	return nil
}

func (s store) replace(from, to string, next programs) error {
	if err := s.prepare(from, to, next); err != nil {
		if s.exists(journal) {
			if e := s.recover(); e != nil {
				return e
			}
		} else {
			s.clean(pending)
		}
		return err
	}
	failed := false
	for _, name := range programNames {
		if s.Rename(pending+"/"+name+".new", name) != nil {
			failed = true
			break
		}
	}
	if !failed && s.syncDir(".") == nil && s.Rename(pending+"/version.new", marker) == nil {
		if s.syncDir(".") != nil {
			return errRecovery
		}
		return s.recover()
	}
	if err := s.recover(); err != nil {
		return err
	}
	return errStorage
}

func openStore(dir string) (store, string, error) {
	clean := filepath.Clean(dir)
	i, err := os.Lstat(clean)
	if err != nil || !i.IsDir() {
		return store{}, "", errNoCore
	}
	root, err := os.OpenRoot(clean)
	if err != nil {
		return store{}, "", errNoCore
	}
	s := store{root}
	if err = s.recover(); err != nil {
		s.Close()
		return store{}, "", err
	}
	v, err := s.version()
	if err != nil {
		s.Close()
		return store{}, "", err
	}
	return s, v, nil
}

func installed(dir string) (string, string, error) {
	s, v, err := openStore(dir)
	if err != nil {
		return noCore, noCore, err
	}
	defer s.Close()
	if v == noCore {
		return noCore, noCore, errNoCore
	}
	prev, _ := s.backup(v)
	return v, prev, nil
}

func applyPackage(dir string, data []byte, version string, initial bool) error {
	if !validVersion(version) {
		return errInvalidPackage
	}
	s, active, err := openStore(dir)
	if err != nil {
		return err
	}
	defer s.Close()
	if initial != (active == noCore) {
		return errNoCore
	}
	if compareVersions(active, version) >= 0 {
		return errors.New("Core is already up to date")
	}
	next, err := readPackage(data)
	if err != nil {
		return err
	}
	return s.replace(active, version, next)
}

func installBytes(dir string, data []byte, version string) error {
	return applyPackage(dir, data, version, false)
}

func install(dir, zipPath, version string) error {
	data, err := packageFile(zipPath)
	if err != nil {
		return err
	}
	return installBytes(dir, data, version)
}

func bootstrap(dir, zipPath, version string) error {
	data, err := packageFile(zipPath)
	if err != nil {
		return err
	}
	return applyPackage(dir, data, version, true)
}

func rollback(dir string) error {
	s, active, err := openStore(dir)
	if err != nil {
		return err
	}
	defer s.Close()
	if active == noCore {
		return errNoCore
	}
	from, next := s.backup(active)
	if from == noCore {
		return errNoRollback
	}
	return s.replace(active, from, next)
}
