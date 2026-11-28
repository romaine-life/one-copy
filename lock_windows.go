//go:build windows

package onecopy

import (
	"errors"

	"golang.org/x/sys/windows"
)

// mutex is the held lock: a handle to the named mutex. Windows destroys the mutex with
// its last handle, so the next claim after this process ends takes it. The handle isn't
// inheritable, so no program this one starts holds it.
type mutex windows.Handle

func (m mutex) release() { _ = windows.CloseHandle(windows.Handle(m)) }

// take makes the mutex Local\one-copy-<full>, in this sign-in session's namespace, and
// returns nil when it already existed: another copy holds it. A copy that finds it held
// closes its own handle at once, so the mutex goes when its holder does.
func take(full string) (held, error) {
	name, err := windows.UTF16PtrFromString(`Local\one-copy-` + full)
	if err != nil {
		return nil, err
	}
	h, err := windows.CreateMutex(nil, false, name)
	if errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
		_ = windows.CloseHandle(h)
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	return mutex(h), nil
}
