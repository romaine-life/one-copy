//go:build windows

package onecopy

import (
	"errors"
	"os"
	"os/exec"
	"strings"
	"testing"
	"time"

	"golang.org/x/sys/windows"
)

// holdAs is a test's holder: the mutex, with pid recorded beside it when given, as a
// holder that is starting (no id yet) or that died with its id since given to another
// process.
func holdAs(t *testing.T, full string, pid *uint32) mutex {
	t.Helper()
	name, _ := windows.UTF16PtrFromString(`Local\one-copy-` + full)
	h, err := windows.CreateMutex(nil, false, name)
	if err != nil {
		t.Fatalf("make the mutex %s: %v", full, err)
	}
	held := mutex{mutex: h}
	if pid != nil {
		held.pid = recordPid(full, *pid)
	}
	return held
}

func TestTheHolderRecordsItsProcessID(t *testing.T) {
	name := unique(t)
	if _, ok := holderPid(name); ok {
		t.Fatal("a process id recorded before anyone holds the lock")
	}
	lock := mustClaim(t, name)
	refused(t, name)
	if pid, ok := holderPid(name); !ok || pid != uint32(os.Getpid()) {
		t.Fatalf("recorded holder %d, %v; want %d", pid, ok, os.Getpid())
	}
	lock.Release()
	if _, ok := holderPid(name); ok {
		t.Fatal("a process id still recorded after the lock went")
	}
}

// A second copy of a running app is told at once, not after the retry. The bound is
// generous: the answer takes milliseconds, the retry 5 seconds.
func TestARunningHolderIsAnsweredAtOnce(t *testing.T) {
	name := unique(t)
	startHolder(t, name)
	start := time.Now()
	_, err := claimWithin(name, retry)
	took := time.Since(start)
	if !errors.Is(err, ErrAlreadyOpen) {
		t.Fatalf("claim while a copy runs: got %v, want ErrAlreadyOpen", err)
	}
	if took >= 1500*time.Millisecond {
		t.Fatalf("a running holder took %v to answer", took)
	}
}

// A holder the claim can't see running is waited for, and its lock taken once it goes:
// one that hasn't recorded its id yet, one whose recorded process has ended, and one
// whose id now names some other program.
func TestAHolderNotSeenRunningIsWaitedFor(t *testing.T) {
	ended := exec.Command(os.Args[0], "-test.list", "^$")
	if err := ended.Run(); err != nil {
		t.Fatalf("run a process that ends: %v", err)
	}
	gone := uint32(ended.Process.Pid)
	other := exec.Command("cmd.exe", "/c", "pause")
	stdin, err := other.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := other.Start(); err != nil {
		t.Fatalf("start another program: %v", err)
	}
	defer func() {
		_ = other.Process.Kill()
		_ = stdin.Close()
		_ = other.Wait()
	}()
	otherPid := uint32(other.Process.Pid)
	for _, c := range []struct {
		name string
		pid  *uint32
	}{{"no id", nil}, {"ended", &gone}, {"another program", &otherPid}} {
		full := unique(t) + "-" + strings.ReplaceAll(c.name, " ", "-")
		held := holdAs(t, full, c.pid)
		go func() {
			time.Sleep(300 * time.Millisecond)
			held.release()
		}()
		taken, err := claimWithin(full, retry)
		if err != nil {
			t.Fatalf("%s: got %v, want the lock", c.name, err)
		}
		taken.Release()
	}
}
