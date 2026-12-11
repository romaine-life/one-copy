// Keeps each interactive home app to one copy (FP-17, AHT-218).
//
// An app calls one_copy_claim_or_say (a terminal app in the world's one process),
// one_copy_claim_or_exit (a terminal app that is its own program) or one_copy_claim_or_focus (a
// desktop app) at the start of its interactive run, never at the top of main: its subcommands, a
// --list, a version or an engine it starts must still run while it is open. The first copy holds a per-user
// named lock until it ends; a later copy prints "<name> is already open" and exits 1, or brings
// the running copy's window forward and exits 0.
//
// The lock is a named mutex, Local\one-copy-<name>, on Windows, and an flock on <name>.lock in a
// folder the caller names on macOS and Linux. Neither is inherited by a program the app starts,
// and the OS lets either go when the process ends, crash included.
//
// A claim that finds the lock held answers at once when the holder is running. On Windows it
// reads the holder's recorded process id and sees that process running and the same program;
// when it isn't (a holder ending, an id given to some other program since), the claim waits on
// that process's exit for up to 5 seconds and tries once more. A holder with no id recorded yet,
// or whose process can't be opened, is answered at once. On macOS and Linux the flock records no holder, so a claim there answers at
// once (the Rust tried again for 5 seconds).
//
// one-copy reads no environment (kb c-world-strangers-enforced): the scope and the lock folder
// are handed to it by its caller, and through the caller by the world.
#ifndef ONE_COPY_H
#define ONE_COPY_H

#include <stddef.h>
#include <stdint.h>

#include "base.h"

// Where a claim's lock is, handed by the caller. scope, when not empty, is appended to every lock
// name, so a copy on a throwaway test world runs beside his. folder is the folder lock files go in
// on macOS and Linux, made when it isn't there (unused on Windows, where the lock is a named
// mutex).
struct one_copy_place {
    str scope;
    str folder;
};

// A held claim, let go by one_copy_drop or when the process ends. Its handles (Windows) or file
// (macOS, Linux) are the OS's; nothing in it is allocated.
struct one_copy_lock {
    void *handles[2]; // Windows: the mutex, and the shared memory holding the recorded id
    int fd;           // macOS and Linux: the lock file
};

// Why a claim didn't take the lock.
enum one_copy_why : uint8_t {
    one_copy_already_open, // another copy holds it
    one_copy_bad_name,     // the name, or the scope, can't name a lock; the text says which
    one_copy_os,           // the OS couldn't make the lock; the text is "lock <full name>: <the OS's words>"
};

// Takes the per-user lock called name, at place, for this process. status_failed with *why
// one_copy_already_open when another copy holds it. On Windows a holder seen running is answered
// at once, and one that is ending is waited on for up to 5 seconds and then tried once more; a
// holder with no recorded id, or whose process can't be opened, is answered at once. On macOS
// and Linux a held lock is answered at once. On failure *lock holds nothing, and dropping it is
// harmless. err's text is what the Rust's Error displayed:
// "already open", what was wrong with the name, or "lock <full name>: <the OS's words>".
STATUS enum status one_copy_claim(str name, struct one_copy_place place, struct one_copy_lock *lock,
                                  enum one_copy_why *why, struct error *err);

// Lets a claim go before the process ends.
void one_copy_drop(struct one_copy_lock *lock);

// Holds the lock called name for the rest of the process's life, or, when another copy holds it,
// prints "<name> is already open" to stderr and exits 1. A lock that can't be checked at all is
// reported on stderr and the app starts anyway: a lock that fails never keeps him out of his app.
void one_copy_claim_or_exit(str name, struct one_copy_place place);

// one_copy_claim_or_exit for an app in the world's one process (kb c-world-is-one-process), where
// exiting would end every app and a lock held for the process's life would keep the app shut out
// once closed: true with *lock held, which the app lets go with one_copy_drop when its run ends;
// false when another copy holds it (in this process or another), with "<name> is already open"
// said on stderr, for the app to return 1. A lock that can't be checked is said as
// one_copy_claim_or_exit says it and is true, with *lock holding nothing (dropping it is harmless).
bool one_copy_claim_or_say(str name, struct one_copy_place place, struct one_copy_lock *lock);

// A desktop app's claim: holds the lock called name for the rest of the process's life, or, when
// another copy holds it, brings that copy's window forward (one_copy_focus_running) and exits 0.
// status_failed is a lock that couldn't be checked, which the app logs and runs on; it is never
// one_copy_already_open.
STATUS enum status one_copy_claim_or_focus(str name, struct one_copy_place place, struct error *err);

// Brings the window of the copy holding name forward: its visible top-level window, restored if
// minimized. false when it found none: nobody holds the lock, the holder has no window yet, or
// (macOS, Linux) there is no window to find. Windows gives the foreground only to a process
// allowed to take it, such as one he just started; when it refuses, the window flashes in the
// taskbar instead.
bool one_copy_focus_running(str name, struct one_copy_place place);

#endif
