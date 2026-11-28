//go:build darwin || linux

package onecopy

import (
	"errors"
	"os"
	"path/filepath"
	"syscall"
)

// file is the held lock: a descriptor with an flock on it, opened close-on-exec so no
// program this one starts holds it. It is a bare descriptor, not an *os.File, whose
// finalizer would close it, and the lock with it, once nothing referred to it.
type file int

func (f file) release() { _ = syscall.Close(int(f)) }

// take flocks one-copy/<full>.lock in the lock folder and returns nil when another
// process holds it. An flock belongs to the open file, so a second claim in this same
// process is refused too.
func take(full string) (held, error) {
	dir, err := lockDir()
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return nil, err
	}
	fd, err := syscall.Open(filepath.Join(dir, full+".lock"), syscall.O_RDWR|syscall.O_CREAT|syscall.O_CLOEXEC, 0o600)
	if err != nil {
		return nil, err
	}
	if err := syscall.Flock(fd, syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		_ = syscall.Close(fd)
		if errors.Is(err, syscall.EWOULDBLOCK) {
			return nil, nil
		}
		return nil, err
	}
	return file(fd), nil
}

// holderRunning is false: the flock records no holder to look up, so a claim that finds
// the lock held tries again for the whole retry.
func holderRunning(string) bool { return false }

// lockDir is one-copy in $XDG_RUNTIME_DIR, the user's own folder that ends with the
// sign-in, else in the user's cache folder.
func lockDir() (string, error) {
	if runtime := os.Getenv("XDG_RUNTIME_DIR"); runtime != "" {
		if info, err := os.Stat(runtime); err == nil && info.IsDir() {
			return filepath.Join(runtime, "one-copy"), nil
		}
	}
	cache, err := os.UserCacheDir()
	if err != nil {
		return "", err
	}
	return filepath.Join(cache, "one-copy"), nil
}
