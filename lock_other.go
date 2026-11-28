//go:build !windows && !darwin && !linux

package onecopy

import (
	"errors"
	"runtime"
)

// take has no lock to make on a platform no home app runs on, so every claim reports it
// and the app starts anyway.
func take(string) (held, error) {
	return nil, errors.New("one-copy has no lock on " + runtime.GOOS)
}

func holderRunning(string) bool { return false }
