// Package onecopy keeps each interactive home app to one copy (FP-17, AHT-218).
//
// An app calls [ClaimOrExit] at the start of its interactive run, never at the top of
// main: its subcommands, a --list, a version or an engine it starts must still run while
// it is open. The first copy holds a per-user named lock until it ends; a later copy
// prints "<name> is already open" and exits 1. The at menu brings the one copy's window
// to him, so a second copy has nothing else to do.
//
// The lock is a named mutex, Local\one-copy-<name>, on Windows, and an flock on
// one-copy/<name>.lock in $XDG_RUNTIME_DIR or the user's cache folder on macOS and Linux.
// Neither is inherited by a program the app starts, and the OS lets either go when the
// process ends, crash included.
//
// A claim that finds the lock held answers at once when the holder is running. On
// Windows it reads the holder's recorded process id and sees that process running and
// the same program; only when it can't (no id yet, a holder ending, an id given to some
// other program since) does it try again, for up to 5 seconds. looper and tuner update
// themselves with tmux respawn-pane -k, which terminates the old copy and starts the new
// one in the same step (at-tmux win32/win32-pty.c:416-418), so the new copy starts while
// the old one's lock is still going. On macOS and Linux the flock records no holder, so a
// claim there always tries again for the 5 seconds.
//
// ONE_COPY_SCOPE, when set, is appended to the name, so a copy started on a throwaway
// tmux server for a test runs beside his.
package onecopy

import (
	"errors"
	"fmt"
	"os"
	"time"
)

// ErrAlreadyOpen is [Claim]'s answer when another copy holds the lock.
var ErrAlreadyOpen = errors.New("already open")

// ScopeVariable names the environment variable whose value, when set, is appended to
// every lock name.
const ScopeVariable = "ONE_COPY_SCOPE"

// retry is how long a claim keeps trying a lock whose holder isn't seen running, and
// poll how often.
const (
	retry = 5 * time.Second
	poll  = 50 * time.Millisecond
)

// Lock is a held claim. The OS keeps it until [Lock.Release] or the process's end, so a
// Lock nobody keeps a reference to is still held.
type Lock struct {
	held held
}

// held is a platform's lock (lock_windows.go, lock_unix.go). The platform's take returns
// a nil held when another copy has the lock, and its holderRunning says whether that copy
// is seen running.
type held interface{ release() }

// Release lets the lock go before the process ends. Calling it again does nothing.
func (l *Lock) Release() {
	if l == nil || l.held == nil {
		return
	}
	l.held.release()
	l.held = nil
}

// Claim takes the per-user lock called name for this process. It returns
// [ErrAlreadyOpen] when another copy holds it: at once when that copy is seen running,
// else when it still holds it after 5 seconds. Another error is a name that isn't usable
// or a lock the OS couldn't make.
func Claim(name string) (*Lock, error) {
	return claimWithin(name, retry)
}

// ClaimOrExit holds the lock called name for the rest of the process's life, or, when
// another copy holds it, prints "<name> is already open" to stderr and exits 1. A lock
// that can't be checked at all is reported on stderr and the app starts anyway: a lock
// that fails never keeps him out of his app.
func ClaimOrExit(name string) {
	claimOrExitWithin(name, retry)
}

func claimOrExitWithin(name string, wait time.Duration) {
	_, err := claimWithin(name, wait)
	switch {
	case err == nil:
	case errors.Is(err, ErrAlreadyOpen):
		fmt.Fprintf(os.Stderr, "%s is already open\n", name)
		os.Exit(1)
	default:
		fmt.Fprintf(os.Stderr, "%s: couldn't check for another open copy (%v); starting anyway\n", name, err)
	}
}

func claimWithin(name string, wait time.Duration) (*Lock, error) {
	full, err := lockName(name)
	if err != nil {
		return nil, err
	}
	deadline := time.Now().Add(wait)
	for {
		h, err := take(full)
		if err != nil {
			return nil, fmt.Errorf("lock %s: %w", full, err)
		}
		if h != nil {
			return &Lock{held: h}, nil
		}
		if holderRunning(full) || !time.Now().Before(deadline) {
			return nil, ErrAlreadyOpen
		}
		time.Sleep(poll)
	}
}

// lockName is name with ONE_COPY_SCOPE appended when it's set, checked to be usable in a
// mutex name and a file name.
func lockName(name string) (string, error) {
	if !valid(name) {
		return "", fmt.Errorf("%q isn't a usable name: use letters, digits, '.', '_' and '-'", name)
	}
	scope := os.Getenv(ScopeVariable)
	if scope == "" {
		return name, nil
	}
	if !valid(scope) {
		return "", fmt.Errorf("%s=%q isn't usable: use letters, digits, '.', '_' and '-'", ScopeVariable, scope)
	}
	return name + "-" + scope, nil
}

func valid(s string) bool {
	if s == "" || s == "." || s == ".." {
		return false
	}
	for _, r := range s {
		ok := r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' || r == '.' || r == '_' || r == '-'
		if !ok {
			return false
		}
	}
	return true
}
