// Keeps each interactive home app to one copy (FP-17, AHT-218).
//
// An app calls one_copy_claim_or_exit (a terminal app) or one_copy_claim_or_focus (a desktop app)
// at the start of its interactive run, never at the top of main: its subcommands, a --list, a
// version or an engine it starts must still run while it is open. The first copy holds a per-user
// named lock until it ends; a later copy prints "<name> is already open" and exits 1, or brings
// the running copy's window forward and exits 0.
//
// The lock is a named mutex, Local\one-copy-<name>, on Windows, and an flock on
// one-copy/<name>.lock in $XDG_RUNTIME_DIR or the user's cache folder on macOS and Linux. Neither
// is inherited by a program the app starts, and the OS lets either go when the process ends,
// crash included.
//
// A claim that finds the lock held answers at once when the holder is running. On Windows it
// reads the holder's recorded process id and sees that process running and the same program;
// only when it can't (no id yet, a holder ending, an id given to some other program since) does
// it try again, for up to 5 seconds. On macOS and Linux the flock records no holder, so a claim
// there always tries again for the 5 seconds.
//
// ONE_COPY_SCOPE, when set, is appended to the name, so a copy started on a throwaway tmux
// server for a test runs beside his.
#ifndef ONE_COPY_H
#define ONE_COPY_H

#include <stddef.h>
#include <stdint.h>

#include "base.h"

// The environment variable whose value, when set, is appended to every lock name.
#define ONE_COPY_SCOPE_VARIABLE "ONE_COPY_SCOPE"

// A held claim, let go by one_copy_drop or when the process ends. Its handles (Windows) or file
// (macOS, Linux) are the OS's; nothing in it is allocated.
struct one_copy_lock {
    intptr_t os[2];
};

// Why a claim didn't take the lock.
enum one_copy_why : uint8_t {
    one_copy_already_open, // another copy holds it
    one_copy_bad_name,     // the name, or ONE_COPY_SCOPE, can't name a lock; the text says which
    one_copy_os,           // the OS couldn't make the lock; the text is "lock <full name>: <the OS's words>"
};

// Takes the per-user lock called name for this process. status_failed with *why
// one_copy_already_open when another copy holds it: at once when that copy is seen running, else
// when it still holds it after 5 seconds. err's text is what the Rust's Error displayed:
// "already open", what was wrong with the name, or "lock <full name>: <the OS's words>".
STATUS enum status one_copy_claim(str name, struct one_copy_lock *lock, enum one_copy_why *why, struct error *err);

// Lets a claim go before the process ends.
void one_copy_drop(struct one_copy_lock *lock);

// Holds the lock called name for the rest of the process's life, or, when another copy holds it,
// prints "<name> is already open" to stderr and exits 1. A lock that can't be checked at all is
// reported on stderr and the app starts anyway: a lock that fails never keeps him out of his app.
void one_copy_claim_or_exit(str name);

// A desktop app's claim: holds the lock called name for the rest of the process's life, or, when
// another copy holds it, brings that copy's window forward (one_copy_focus_running) and exits 0.
// status_failed is a lock that couldn't be checked, which the app logs and runs on; it is never
// one_copy_already_open.
STATUS enum status one_copy_claim_or_focus(str name, struct error *err);

// Brings the window of the copy holding name forward: its visible top-level window, restored if
// minimized. false when it found none: nobody holds the lock, the holder has no window yet, or
// (macOS, Linux) there is no window to find. Windows gives the foreground only to a process
// allowed to take it, such as one he just started; when it refuses, the window flashes in the
// taskbar instead.
bool one_copy_focus_running(str name);

#endif
