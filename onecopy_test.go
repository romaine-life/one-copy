package onecopy

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"runtime"
	"strings"
	"testing"
)

// TestMain is also the child process the tests below start: ONE_COPY_TEST_CHILD says
// what it does with the name in ONE_COPY_TEST_NAME, and it never runs the tests.
func TestMain(m *testing.M) {
	name := os.Getenv("ONE_COPY_TEST_NAME")
	switch os.Getenv("ONE_COPY_TEST_CHILD") {
	case "claim-or-exit":
		claimOrExitWithin(name, 0)
		os.Exit(0)
	case "hold-and-exit":
		if _, err := claimWithin(name, 0); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		os.Exit(0) // without Release: the lock goes with the process
	case "hold":
		if _, err := claimWithin(name, 0); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		fmt.Println(heldLine)
		_, _ = io.Copy(io.Discard, os.Stdin) // runs until the test ends it
		os.Exit(0)
	}
	os.Exit(m.Run())
}

// unique is a name no running app and no other test run uses, with no scope. On macOS
// and Linux its lock file goes in the test's own folder, removed when the test ends.
func unique(t *testing.T) string {
	t.Setenv(ScopeVariable, "")
	t.Setenv("XDG_RUNTIME_DIR", t.TempDir())
	return fmt.Sprintf("test-%s-%d", t.Name(), os.Getpid())
}

func mustClaim(t *testing.T, name string) *Lock {
	t.Helper()
	lock, err := claimWithin(name, 0)
	if err != nil {
		t.Fatalf("claim %s: %v", name, err)
	}
	return lock
}

func refused(t *testing.T, name string) {
	t.Helper()
	if _, err := claimWithin(name, 0); !errors.Is(err, ErrAlreadyOpen) {
		t.Fatalf("claim %s while held: got %v, want ErrAlreadyOpen", name, err)
	}
}

// heldLine is what a hold child prints once it holds the lock.
const heldLine = "one-copy-test-held"

// startHolder starts this test binary as a hold child holding the lock name, and returns
// once it holds it. The child is killed when the test ends, if it's still running.
func startHolder(t *testing.T, name string) *exec.Cmd {
	t.Helper()
	cmd := exec.Command(os.Args[0])
	cmd.Env = append(os.Environ(), "ONE_COPY_TEST_CHILD=hold", "ONE_COPY_TEST_NAME="+name)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatalf("start the holder: %v", err)
	}
	t.Cleanup(func() {
		_ = cmd.Process.Kill()
		_ = stdin.Close()
		_ = cmd.Wait()
	})
	lines := bufio.NewScanner(stdout)
	for lines.Scan() {
		if strings.Contains(lines.Text(), heldLine) {
			return cmd
		}
	}
	t.Fatal("the holder ended without taking the lock")
	return nil
}

// child runs this test binary as the child TestMain describes and returns its exit code
// and stderr.
func child(t *testing.T, mode, name string) (int, string) {
	t.Helper()
	cmd := exec.Command(os.Args[0])
	cmd.Env = append(os.Environ(), "ONE_COPY_TEST_CHILD="+mode, "ONE_COPY_TEST_NAME="+name)
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	err := cmd.Run()
	var exit *exec.ExitError
	if err != nil && !errors.As(err, &exit) {
		t.Fatalf("start the child: %v", err)
	}
	return cmd.ProcessState.ExitCode(), stderr.String()
}

func TestASecondClaimIsRefusedUntilReleased(t *testing.T) {
	name := unique(t)
	lock := mustClaim(t, name)
	refused(t, name)
	lock.Release()
	lock.Release() // a second Release does nothing
	mustClaim(t, name).Release()
}

func TestTheScopeGivesASeparateLock(t *testing.T) {
	name := unique(t)
	defer mustClaim(t, name).Release()

	t.Setenv(ScopeVariable, "throwaway")
	scoped := mustClaim(t, name)
	refused(t, name)
	t.Setenv(ScopeVariable, "another")
	mustClaim(t, name).Release()
	scoped.Release()
}

// tmux respawn-pane -k's update: the holder is terminated and the new copy claims at
// once, while the old one's lock may still be held.
func TestAClaimWhileTheHolderIsTerminatedTakesTheLock(t *testing.T) {
	name := unique(t)
	holder := startHolder(t, name)
	if err := holder.Process.Kill(); err != nil {
		t.Fatal(err)
	}
	taken, err := claimWithin(name, retry)
	if err != nil {
		t.Fatalf("claim while the holder ends: %v", err)
	}
	taken.Release()
}

func TestALockNothingRefersToIsStillHeld(t *testing.T) {
	name := unique(t)
	mustClaim(t, name)
	runtime.GC()
	runtime.GC()
	refused(t, name)
}

func TestASecondCopyPrintsItsLineAndExits(t *testing.T) {
	name := unique(t)
	lock := mustClaim(t, name)
	code, stderr := child(t, "claim-or-exit", name)
	if want := name + " is already open\n"; code != 1 || stderr != want {
		t.Fatalf("second copy: exit %d, stderr %q; want exit 1, %q", code, stderr, want)
	}
	lock.Release()
	if code, stderr := child(t, "claim-or-exit", name); code != 0 || stderr != "" {
		t.Fatalf("only copy: exit %d, stderr %q; want exit 0 and nothing", code, stderr)
	}
}

func TestALockGoesWithItsProcess(t *testing.T) {
	name := unique(t)
	if code, stderr := child(t, "hold-and-exit", name); code != 0 {
		t.Fatalf("child holding the lock: exit %d, %s", code, stderr)
	}
	mustClaim(t, name).Release()
}

func TestNamesAreChecked(t *testing.T) {
	unique(t)
	for _, name := range []string{"", ".", "..", "a/b", `a\b`, "a b", "tuner:1"} {
		if _, err := claimWithin(name, 0); err == nil || errors.Is(err, ErrAlreadyOpen) {
			t.Errorf("claim %q: got %v, want a name error", name, err)
		}
	}
	t.Setenv(ScopeVariable, "a/b")
	if _, err := claimWithin("tuner", 0); err == nil || errors.Is(err, ErrAlreadyOpen) {
		t.Errorf("claim with scope a/b: got %v, want a scope error", err)
	}
}
