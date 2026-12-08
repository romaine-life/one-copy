# one-copy

> A library of [ordos](https://forgejo.romaine.life/ix/ix): ordos is its first consumer,
> and what ordos needs decides a change here. Repositories outside ordos use it too, from
> `forgejo.romaine.life/ix/one-copy`; what they need comes second.

One copy of each interactive home app, and the library every app holds it with
([FP-17](https://openproject.home.romaine.life/wp/FP-17),
[AHT-218](https://openproject.home.romaine.life/wp/AHT-218)). Nelson decided every
interactive app in the at menu is one copy: the menu brings its one window to you, and a
second copy opened some other way (typed in a shell, started by a script or a Claude
session) refuses to start. A terminal app prints `<app> is already open` and exits; a
desktop app (String Lab) brings the running copy's window forward instead.

A component of the [ix](https://forgejo.romaine.life/ix/ix) world, in C (ORD-129, ORD-150; the
Rust it was ported from is in this repository's history up to `ae6f69d`, and the Go module before
it at v0.1.3). mGBA, in C, keeps its own code for the same lock.

## Using it

Call it at the start of the app's interactive run, never at the top of `main`: a
subcommand, a `--list`, a `version`, a `--demo` or an engine the app starts must still run
while the app is open (guitar-tabs' `import`, shows-remote's `status`, fisch-coach's
`engine`). The lock is held until the process ends.

```c
#include "one_copy.h"

// A terminal app: "tuner is already open" on stderr, exit 1.
one_copy_claim_or_exit(STR("tuner"));

// A desktop app: brings the running copy's window forward and exits 0. A failure is a lock
// that couldn't be checked; the app runs on and logs it.
struct error err;
if (one_copy_claim_or_focus(STR("string-lab"), &err) != status_ok) {
    /* log "one-copy check failed" with error_text(&err) */
}
```

| Call | Does |
| --- | --- |
| `one_copy_claim_or_exit(str name)` | Holds the lock for the process's life, or prints `<name> is already open` to stderr and exits 1 |
| `one_copy_claim_or_focus(str name, struct error *err)` | Holds the lock for the process's life, or brings the running copy's window forward and exits 0 |
| `one_copy_claim(str name, struct one_copy_lock *lock, enum one_copy_why *why, struct error *err)` | The lock as a value: `status_failed` with `one_copy_already_open` when another copy holds it ([when it answers](#the-lock)), `one_copy_bad_name` or `one_copy_os` otherwise |
| `one_copy_drop(struct one_copy_lock *lock)` | Lets it go before the process ends |
| `one_copy_focus_running(str name)` | Brings the holder's window forward; `false` when it found none |

A name is letters, digits, `.`, `_` and `-`: the app's own name, as the at menu knows it.
When the lock can't be checked at all (the OS refused to make it), `one_copy_claim_or_exit`
prints `<name>: couldn't check for another open copy (<error>); starting
anyway` and the app runs, as at-terminal's lock does: a lock that fails never keeps him
out of his app. `err`'s text is the Rust's `Error` as it displayed: `already open`, what is
wrong with the name, or `lock <full name>: <the OS's words> (os error <n>)`.

## What a later port relies on

- **Its prefix is `one_copy_`** (`ONE_COPY_` for macros), in the `prefix` file the house checker
  reads. It takes names as base's `str` and reports through base's `struct error`
  (`--with base=<ix/base checkout>`).
- **Nothing is left allocated:** a held lock is the OS's handles (`struct one_copy_lock`), so an
  app that claims and runs on passes the allocator's leak check at exit (kb
  c-world-verification). The calls grab the full lock name from base's heap and drop it before
  they return, before `exit` too.
- **Its OS calls are in one file, `src/os.c`,** marked `// house: os` (Nelson, 2026-12-08: an
  exception to kb c-world-platforms, as the Rust called the OS itself). `src/one_copy_os.h`
  declares them; every file of `src/` includes it first, as it defines `_DEFAULT_SOURCE` for
  POSIX's names under `-std=c23` in the component's one unit.
- **stderr is written as bytes** (`WriteFile`, `write`), so the line ends in `
` on Windows too,
  as the Rust's `eprintln!` wrote it.

## The lock

- **Windows:** the named mutex `Local\one-copy-<name>`, in his sign-in session's
  namespace. The handle isn't inherited, so a program the app starts never holds it, and
  Windows destroys the mutex with its last handle when the app ends, crash included. The
  copy that takes it also records its process id in the named shared memory
  `Local\one-copy-<name>-pid` (4 bytes, a native-endian `u32`), as the Go module wrote it,
  so a copy built with either reads the other's.
- **macOS and Linux:** an `flock` on `one-copy/<name>.lock` in `$XDG_RUNTIME_DIR`, else
  the user's cache folder (`~/Library/Caches`, `$XDG_CACHE_HOME` or `~/.cache`), opened
  close-on-exec. The lock goes with the process; the file stays, empty.
- **Answering:** on Windows, a claim that finds the lock held reads the holder's recorded
  process id and answers at once (`<name> is already open`, or the window brought forward)
  when that process is running and is the same program: it opens
  (`PROCESS_QUERY_LIMITED_INFORMATION`), isn't signaled, its exit code is still
  `STILL_ACTIVE`, and its image's file name (`QueryFullProcessImageNameW`, compared without
  its folder or case) is this process's own. A second copy of a running app is told in
  milliseconds.
- **A copy still ending:** when the holder isn't seen running, the claim tries again for up
  to 5 seconds before it says another copy is open: the holder has made the mutex but not
  yet recorded its id, it has ended or is ending, or its id now names some other program (a
  holder that died and whose id Windows gave to a new process). looper and tuner update
  themselves with `tmux respawn-pane -k`, which terminates the old copy and starts the new
  one in the same step (at-tmux `win32/win32-pty.c:416-418`), so the new copy starts while
  the old one's lock is still going. A terminated process stays unsignaled for a while with
  the lock still held, but its exit code is set at once, so the exit code is what tells it
  from a running one. On macOS and Linux the `flock` records no holder, and a claim that
  finds it held always tries again for the 5 seconds.
- **Test runs:** `ONE_COPY_SCOPE`, when set, is appended to the name
  (`one-copy-tuner-<scope>`), so a copy started on a throwaway tmux server runs beside his
  instead of being refused, as `FZT_FILES_DATA` moves fzt-files' data. It takes the same
  characters as a name.

## Desktop apps

`focus_running` reads the holder's recorded process id, finds that process's visible
top-level window (`EnumWindows`, `GetWindowThreadProcessId`), restores it if minimized and
calls `SetForegroundWindow`. The second copy was just started by him, so it holds the right
to give the foreground away. On macOS and Linux there is no window to find:
`focus_running` returns `false` and `claim_or_focus` just exits 0.

## How it fits together

| Path | Holds |
| --- | --- |
| `include/one_copy.h` | The calls |
| `src/one_copy.c` | The checked name, the scope and the retry |
| `src/os.c` | The lock per platform (`// house: os`): on Windows also the recorded process id, the check that its holder is running, and the window search; on macOS and Linux the flock. A platform no home app runs on isn't built |
| `src/one_copy_os.h` | What `os.c` gives `one_copy.c`, and what the tests reach below the public calls |
| `test/one_copy_test.c` | The tests (`// house: os`, as they start and end child processes); the test program is also the child process they start, by `ONE_COPY_TEST_CHILD` |

## Testing

With Ammon and its pinned toolchain (romaine-life/ammon), beside a checkout of ix/base:

    ammon . --name one-copy --with base=<ix/base checkout>

The tests claim a name twice and see the second refused, release it and see
it taken, see `ONE_COPY_SCOPE` give a separate lock, and run child processes: to see
`one_copy_claim_or_exit` print its line and exit 1, to see a lock freed when its
holder exits without letting it go, and to see a claim made the moment its holder is
terminated take the lock, as tmux's respawn does. On Windows they also read back the
holder's recorded process id, see a running child holder answered in under 1.5 seconds
(it takes milliseconds; the retry would take 5), and see a holder not seen running waited
for and its lock taken once it goes: one with no id recorded, one whose recorded process
has ended, and one whose id names another program. Every name is unique to the test run,
so a run beside his open apps never touches their locks, and on macOS and Linux no lock
file outlives the run. Nothing opens a window: bringing one forward is checked by hand in
the first desktop app that takes it.

## How it ships

As a component of the world: every pull request runs the C suite (pipeline-templates
`suites/c`, topic `ci-c`): the build and tests under ASan and UBSan on Windows and Linux,
LeakSanitizer and ThreadSanitizer on Linux, clang-tidy and the house checker. It ships inside
ix.exe once the world is born (kb c-world-birth-playbook), not as a release of its own.
