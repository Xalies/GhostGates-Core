package main

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
)

const (
	coreDir  = "/data/local/tmp/ghostgates"
	cacheDir = "/data/local/tmp/goggles-wifi/update-stage"
	checked  = "checked.txt"
	archive  = "update.zip"
)

var (
	changed         = errors.New("The release changed. Check for updates again.")
	invalidDownload = errors.New("Core download verification failed.")
	busy            = errors.New("An update is already in progress.")
)

// The menu and launcher require the video plane to be idle. Recheck here,
// including for status, because opening the store can finish a repair.
func idle() bool {
	f, err := os.Open("/proc/display/plane")
	if err != nil {
		return false
	}
	defer f.Close()
	scanner := bufio.NewScanner(f)
	disabled := false
	for scanner.Scan() {
		if strings.Contains(scanner.Text(), "plane 4 - video") {
			disabled = scanner.Scan() && strings.Contains(scanner.Text(), "actually disabled")
			break
		}
	}
	if !disabled {
		return false
	}
	if b, e := os.ReadFile(coreDir + "/phase"); e == nil {
		fields := strings.Fields(string(b))
		if len(fields) == 0 {
			return false
		}
		pid, e := strconv.Atoi(fields[len(fields)-1])
		if e != nil || pid <= 1 || syscall.Kill(pid, 0) != syscall.ESRCH {
			return false
		}
	} else if !os.IsNotExist(e) {
		return false
	}
	files, err := filepath.Glob("/proc/[0-9]*/comm")
	if err != nil || len(files) == 0 {
		return false
	}
	for _, path := range files {
		b, _ := os.ReadFile(path)
		switch strings.TrimSpace(string(b)) {
		case "ghostgates", "g3display":
			return false
		}
	}
	return true
}

func openCache(path string) (store, func(), error) {
	if err := os.Mkdir(path, 0700); err != nil && !os.IsExist(err) {
		return store{}, nil, errStorage
	}
	info, e := os.Lstat(path)
	if e != nil || !info.IsDir() || info.Mode().Perm()&0077 != 0 {
		return store{}, nil, errStorage
	}
	lock, e := os.Open(path)
	if e != nil {
		return store{}, nil, errStorage
	}
	if syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB) != nil {
		lock.Close()
		return store{}, nil, busy
	}
	root, e := os.OpenRoot(path)
	if e != nil {
		lock.Close()
		return store{}, nil, errStorage
	}
	return store{root}, func() { root.Close(); lock.Close() }, nil
}

func run(dir, cache, cmd, key string, fetch fetchFunc) (string, string, error) {
	s, closeCache, err := openCache(cache)
	if err != nil {
		return "", "", err
	}
	defer closeCache()
	current, prev, err := installed(dir)
	if err != nil {
		return "", "", err
	}
	switch cmd {
	case "status":
		return current, prev, nil
	case "check", "download":
		// A fresh check invalidates any previous confirmation/download. Resolve
		// latest twice so we can't silently install a different release.
		s.Remove(archive)
		if cmd == "check" {
			s.Remove(checked)
		}
		data, e := fetch(latest, maxManifest)
		if e != nil {
			return "", "", e
		}
		m, e := verify(data, key)
		if e != nil {
			return "", "", e
		}
		if cmd == "check" {
			if compareVersions(current, m.version) < 0 {
				if e = s.write(checked, data, 0600); e != nil {
					return "", "", e
				}
			}
		} else {
			old, e := s.read(checked, int(maxManifest))
			if e != nil || !bytes.Equal(old, data) || compareVersions(current, m.version) >= 0 {
				return "", "", changed
			}
			zip, e := fetch(packageURL(m.version), m.size)
			if e != nil {
				return "", "", e
			}
			if !m.matches(zip) {
				return "", "", invalidDownload
			}
			if e = s.write(archive, zip, 0600); e != nil {
				s.Remove(archive)
				return "", "", e
			}
		}
		return current, m.version, nil
	case "install":
		defer s.Remove(archive)
		defer s.Remove(checked)
		data, e := s.read(checked, int(maxManifest))
		if e != nil {
			return "", "", changed
		}
		m, e := verify(data, key)
		if e != nil {
			return "", "", e
		}
		zip, e := s.read(archive, int(m.size))
		if e != nil || !m.matches(zip) {
			return "", "", invalidDownload
		}
		if e = installBytes(dir, zip, m.version); e != nil {
			return "", "", e
		}
	case "rollback":
		s.Remove(archive)
		s.Remove(checked)
		if e := rollback(dir); e != nil {
			return "", "", e
		}
	default:
		return "", "", errors.New("Unknown update action.")
	}
	return installed(dir)
}

func command(args []string) (string, string, error) {
	if len(args) < 1 || len(args) > 4 {
		return "", "", errors.New("Invalid update request.")
	}
	if !idle() {
		return "", "", errors.New("Stop AR and disconnect the aircraft first.")
	}
	var fetch fetchFunc
	if args[0] == "check" || args[0] == "download" {
		c, e := client(args[1:])
		if e != nil {
			return "", "", e
		}
		defer c.CloseIdleConnections()
		fetch = remote(c)
	} else if len(args) != 1 {
		return "", "", errors.New("Invalid update request.")
	}
	return run(coreDir, cacheDir, args[0], pinnedSPKI, fetch)
}

func main() {
	a, b, e := command(os.Args[1:])
	if e != nil {
		fmt.Println("ERROR", e)
		os.Exit(1)
	}
	fmt.Println("OK", a, b)
}
