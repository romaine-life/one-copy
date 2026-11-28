//go:build windows

package onecopy

import (
	"errors"
	"os"
	"strings"
	"unsafe"

	"golang.org/x/sys/windows"
)

// mutex is the held lock: a handle to the named mutex, and to the shared memory holding
// this process's id when it could be made. Windows destroys each with its last handle,
// so the next claim after this process ends takes them. Neither handle is inheritable,
// so no program this one starts holds them.
type mutex struct {
	mutex, pid windows.Handle
}

func (m mutex) release() {
	_ = windows.CloseHandle(m.mutex)
	if m.pid != 0 {
		_ = windows.CloseHandle(m.pid)
	}
}

// stillActive is the exit code Windows reports for a process that hasn't been given
// one: STILL_ACTIVE.
const stillActive = 259

var openFileMapping = windows.NewLazySystemDLL("kernel32.dll").NewProc("OpenFileMappingW")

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
	return mutex{mutex: h, pid: recordPid(full, uint32(os.Getpid()))}, nil
}

func pidName(full string) *uint16 {
	name, _ := windows.UTF16PtrFromString(`Local\one-copy-` + full + `-pid`) // full has no NUL
	return name
}

// recordPid writes pid (this process's id, but for a test) into the shared memory
// Local\one-copy-<full>-pid: 4 bytes, the id as a native-endian uint32, the layout the
// Rust crate writes too, so an app in either language sees the other's holder. One a
// holder that just ended left open in a reader is written over, which is right: this
// process holds the lock now. 0 when it can't be made: the lock still holds, and a later
// copy waits out the retry.
func recordPid(full string, pid uint32) windows.Handle {
	// An error with a handle is ERROR_ALREADY_EXISTS: a reader still has the last
	// holder's section open.
	section, _ := windows.CreateFileMapping(windows.InvalidHandle, nil, windows.PAGE_READWRITE, 0, 4, pidName(full))
	if section == 0 {
		return 0
	}
	view, err := windows.MapViewOfFile(section, windows.FILE_MAP_WRITE, 0, 0, 4)
	if err != nil {
		_ = windows.CloseHandle(section)
		return 0
	}
	*(*uint32)(unsafe.Add(nil, view)) = pid
	_ = windows.UnmapViewOfFile(view)
	return section
}

// holderPid is the process id the lock's holder recorded, and false when none is.
func holderPid(full string) (uint32, bool) {
	r, _, _ := openFileMapping.Call(windows.FILE_MAP_READ, 0, uintptr(unsafe.Pointer(pidName(full))))
	if r == 0 {
		return 0, false
	}
	section := windows.Handle(r)
	defer windows.CloseHandle(section)
	view, err := windows.MapViewOfFile(section, windows.FILE_MAP_READ, 0, 0, 4)
	if err != nil {
		return 0, false
	}
	pid := *(*uint32)(unsafe.Add(nil, view))
	_ = windows.UnmapViewOfFile(view)
	return pid, pid != 0
}

// holderRunning is whether the lock's holder is a copy that is running: its recorded
// process is running and is this same program. False when there's no id recorded yet,
// the process can't be opened, it has ended or is ending (terminated, it stays
// unsignaled for a while with the lock still held, but its exit code is set at once), or
// the id now belongs to some other program: a holder that died and whose id was given to
// a new process.
func holderRunning(full string) bool {
	pid, ok := holderPid(full)
	return ok && running(pid)
}

func running(pid uint32) bool {
	process, err := windows.OpenProcess(windows.SYNCHRONIZE|windows.PROCESS_QUERY_LIMITED_INFORMATION, false, pid)
	if err != nil {
		return false
	}
	defer windows.CloseHandle(process)
	if event, err := windows.WaitForSingleObject(process, 0); err != nil || event != uint32(windows.WAIT_TIMEOUT) {
		return false
	}
	var code uint32
	if err := windows.GetExitCodeProcess(process, &code); err != nil || code != stillActive {
		return false
	}
	theirs, ok := imageName(process)
	if !ok {
		return false
	}
	ours, ok := imageName(windows.CurrentProcess())
	return ok && theirs == ours
}

// imageName is the file name of process's program, lowercased (tuner.exe), without its
// folder: two releases of one app run from different version folders.
func imageName(process windows.Handle) (string, bool) {
	path := make([]uint16, 32768)
	size := uint32(len(path))
	if err := windows.QueryFullProcessImageName(process, 0, &path[0], &size); err != nil {
		return "", false
	}
	full := windows.UTF16ToString(path[:size])
	return strings.ToLower(full[strings.LastIndexAny(full, `\/`)+1:]), true
}
