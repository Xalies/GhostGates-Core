package main

import (
	"strconv"
	"strings"
)

func validVersion(v string) bool {
	parts := strings.Split(v, ".")
	if len(parts) != 3 || len(parts[0]) > 9 {
		return false
	}
	for i, part := range parts {
		n, e := strconv.ParseUint(part, 10, 31)
		if e != nil || strconv.FormatUint(n, 10) != part || (i > 0 && n > 99) {
			return false
		}
	}
	return v != "0.0.0"
}

func compareVersions(a, b string) int {
	x, y := strings.Split(a, "."), strings.Split(b, ".")
	for i := 0; i < 3; i++ {
		m, _ := strconv.Atoi(x[i])
		n, _ := strconv.Atoi(y[i])
		if m > n {
			return 1
		}
		if m < n {
			return -1
		}
	}
	return 0
}
