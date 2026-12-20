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

// The place is handed down by the world: the scope (empty, or a throwaway test world's) and the
// folder lock files go in on macOS and Linux. one-copy reads no environment.
struct one_copy_place place = {.scope = scope, .folder = lock_folder};

// A terminal app: "tuner is already open" on stderr, exit 1.
one_copy_claim_or_exit(STR("tuner"), place);

// A desktop app: brings the running copy's window forward and exits 0. A failure is a lock
// that couldn't be checked; the app runs on and logs it.
struct error err;
if (one_copy_claim_or_focus(STR("string-lab"), place, &err) != status_ok) {
    /* log "one-copy check failed" with error_text(&err) */
}
```

| Call | Does |
| --- | --- |
| `one_copy_claim_or_exit(str name, struct one_copy_place place)` | Holds the lock for the process's life, or prints `<name> is already open` to stderr and exits 1 |
| `one_copy_claim_or_focus(str name, struct one_copy_place place, struct error *err)` | Holds the lock for the process's life, or brings the running copy's window forward and exits 0 |
| `one_copy_claim(str name, struct one_copy_place place, struct one_copy_lock *lock, enum one_copy_why *why, struct error *err)` | The lock as a value: `status_failed` with `one_copy_already_open` when another copy holds it ([when it answers](#the-lock)), `one_copy_bad_name` or `one_copy_os` otherwise |
| `one_copy_drop(struct one_copy_lock *lock)` | Lets it go before the process ends |
| `one_copy_folder(struct buf *out, str runtime, str cache, str home)` | The folder for `place.folder` on macOS and Linux, from the environment's values its caller read; nothing on Windows |
| `one_copy_focus_running(str name, struct one_copy_place place)` | Brings the holder's window forward; `false` when it found none |
| `one_copy_each_held(each, ctx)` | Each lock this process holds, by its whole name and its descriptor (-1 on Windows), for a move ([A move](#a-move)) |
| `one_copy_handed(str full, int fd, uint32_t from)` | The new build: the world it took over from (process `from`) handed it that lock; the next claim of it takes it over |
| `one_copy_handed_clear()` | The old build has gone: what no claim took is let go |
| `one_copy_hand_back()` | The move failed: each lock this process holds records it again |

`struct one_copy_place` is `{str scope; str folder;}`: the scope appended to every lock name
when it isn't empty, and the folder lock files go in on macOS and Linux (made when it isn't
there; unused on Windows). Both come from the caller (kb c-world-strangers-enforced: a library
below ix/platform reads no environment).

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
- **It calls the OS through ix/platform** (`platform/instance.h`, kb c-world-platforms): the
  mutex, the recorded id, the flock and the window search are platform's, moved there from
  one-copy's own `src/os.c` on 2026-12-19. one-copy names the lock, keeps its lists and says what
  happened.
- **stderr is written as bytes** (platform's `platform_process_stderr`: `WriteFile`, `write`), so the line ends in `\n` on Windows too,
  as the Rust's `eprintln!` wrote it.

## The lock

- **Windows:** the named mutex `Local\one-copy-<name>`, in his sign-in session's
  namespace. The handle isn't inherited, so a program the app starts never holds it, and
  Windows destroys the mutex with its last handle when the app ends, crash included. The
  copy that takes it also records its process id in the named shared memory
  `Local\one-copy-<name>-pid` (4 bytes, a native-endian `u32`), as the Go module wrote it,
  so a copy built with either reads the other's.
- **macOS and Linux:** an `flock` on `<name>.lock` in the folder the caller hands it
  (`place.folder`, made 0700 when it isn't there; the Rust looked up `$XDG_RUNTIME_DIR` or the
  user's cache folder itself), opened close-on-exec. The lock goes with the process; the file stays, empty.
  Every app makes that folder with `one_copy_folder(&folder, runtime, cache, home)`, handing it the
  values of `XDG_RUNTIME_DIR`, `XDG_CACHE_HOME` and `HOME` it read itself: the runtime folder when it
  is one, else the cache's when absolute, else `~/.cache`, with `one-copy` under it (seven apps each
  had a copy of this; spotify-player's left `one-copy` off, so its lock file there moves into it).
- **Answering:** on Windows, a claim that finds the lock held reads the holder's recorded
  process id and answers at once (`<name> is already open`, or the window brought forward)
  when that process is running and is the same program: it opens
  (`PROCESS_QUERY_LIMITED_INFORMATION`), isn't signaled, its exit code is still
  `STILL_ACTIVE`, and its image's file name (`QueryFullProcessImageNameW`, compared without
  its folder or case) is this process's own. A second copy of a running app is told in
  milliseconds.
- **A copy still ending:** when the holder isn't seen running, the claim waits on the recorded
  holder's process to end, for up to 5 seconds, and then tries once more: an event wait on
  the process handle (`WaitForSingleObject`), not a poll. looper and tuner update themselves
  with `tmux respawn-pane -k`, which terminates the old copy and starts the new one in the same
  step (at-tmux `win32/win32-pty.c:416-418`), so the new copy starts while the old one's lock is
  still going. A terminated process stays unsignaled for a while with the lock still held, but
  its exit code is set at once, so the exit code is what tells it from a running one. Where
  this differs from the Rust, which tried again every 50 ms for 5 seconds (ORD-150):
  - a holder that has made the mutex but not yet recorded its id, or whose recorded id no
    process it can open has, is answered `already open` at once: there is nothing to wait on;
  - a holder whose id now names some other program (one that died, and whose id Windows gave
    to a new process) is waited on for the whole 5 seconds, since that program doesn't end,
    and then tried once more;
  - on macOS and Linux the `flock` records no holder and has no timed wait, so a claim that
    finds it held answers at once.
- **Test runs:** the caller's `place.scope`, when not empty, is appended to the name
  (`one-copy-tuner-<scope>`), so a copy started on a throwaway tmux server runs beside his
  instead of being refused, as `FZT_FILES_DATA` moves fzt-files' data. It takes the same
  characters as a name. Where the scope comes from (the Rust read `ONE_COPY_SCOPE`) is the
  world's to say: one-copy reads no environment.

## A move

The world is one process, and a release moves it whole onto a new ix.exe (kb
c-world-is-one-process). The new build restarts each app while the old world still runs and holds
the app's lock, so a plain claim would find "the same program, running" and answer `already open`:
the app was lost (ORD-1047). So the lock is handed over, as each piece of the world hands over its
own state while the move only conducts (kb ordos-move-each-piece-carries-its-own):

- One-copy lists the locks this process holds (a claim adds one, `one_copy_drop` takes it off),
  in fixed lists, so a lock held for the process's life still leaves nothing allocated.
- The old world: entry's "one-copy" part writes each, `one_copy_each_held`: its whole name, and on
  macOS and Linux its descriptor, which the new build inherits at the same number.
- The new build: the part's restore calls `one_copy_handed(full, fd, from)` for each before any
  app starts. The app's claim of a handed name then takes the lock over:
  - on Windows, by keeping the handle `CreateMutexW` gives for the mutex that already exists, and
    recording itself, when the record still names `from`. A copy outside the world that took the
    lock in between is answered as before.
  - on macOS and Linux, by taking the flock again through the inherited descriptor, which shares
    the old world's open file.
- Once the old build has gone, `one_copy_handed_clear` lets go of what no claim took. When the move
  fails, `one_copy_hand_back` records the old world again in each lock it holds.

No app changes for this: it is in the claim every app already makes.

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
| `src/one_copy.c` | The checked name, the scope and the wait |
| `src/one_copy_os.h` | What the tests reach below the public calls; the lock per platform is ix/platform's `platform/instance.h` |
| `test/one_copy_test.c` | The tests, on ix/builder's harness (`<test_harness.h>`): copies of the program are its `CHILD`ren, run by `RUN_CHILD` (`// house: os`, as it reads the working folder on Windows) |

## Testing

In an ix/ix checkout (its ix.md, §8.1), naming this one's folder:

    bootstrap test ix/one-copy=<this checkout>

The tests claim a name twice and see the second refused, release it and see it taken, see a
scope give a separate lock, and run copies of the test program (the harness's `CHILD` and
`RUN_CHILD`): to see `one_copy_claim_or_exit` print its line and exit 1 while the test holds the
lock and exit 0 once it doesn't, to see a scoped copy run beside an unscoped holder, and to see a
lock freed when its holder exits without letting it go, or dies holding it, as tmux's respawn
ends a copy. On Windows they also read back the holder's recorded process id, see a running
holder answered in under 1.5 seconds (it takes milliseconds; the wait would take 5), and see a
holder with nothing to wait on (no id recorded, or an id no process has) answered at once and
its lock taken once it goes. For a move they see a handed lock taken over while its holder still holds it,
a second copy then refused, a handed lock no claim took let go, one let go since taken as new, and
on Windows a handed lock someone else now holds refused and a failed move recording the old world
again. The wait on an ending holder's process isn't tested: it needs a
copy running beside the test, and `RUN_CHILD` waits for its copy to end. Each name carries a
hash of the working folder, the same in the test and its copies, so a run beside his open apps
or another checkout's run never touches their locks; on macOS and Linux the lock files go in
`one-copy-test-locks` under the working folder, removed at the end of each test. Nothing opens
a window: bringing one forward is checked by hand in the first desktop app that takes it.
