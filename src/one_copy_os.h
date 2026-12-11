// one-copy's own pieces: its calls into the OS (os.c, the one file that makes them, kb
// c-world-platforms) and what its tests reach below the public calls. Every file of src/
// includes it first, so POSIX's names are declared before any system header is read: the
// component compiles as one unit.
#ifndef ONE_COPY_OS_H
#define ONE_COPY_OS_H

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L // NOLINT(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): POSIX 2008, under -std=c23 (glibc's sys/file.h declares flock without more)
#endif

#include <stddef.h>
#include <stdint.h>

#include "one_copy.h"

// How long a claim waits for a lock whose holder isn't seen running, in ms.
enum : uint32_t {
    one_copy_retry_ms = 5000,
};

// ---- os.c: the OS ----

// Makes or opens the lock called full (a checked name, zero-terminated), its file in folder on
// macOS and Linux: status_ok with *taken true and lock held, or *taken false when another process
// holds it (lock untouched); status_failed with err ("lock <full>: <the OS's words>") when the OS
// refused.
STATUS enum status one_copy_os_take(const char *full, str folder, struct one_copy_lock *lock, bool *taken,
                                    struct error *err);
// For a lock held by a holder not seen running: on Windows, waits up to ms for the recorded
// holder's process to end (an event, not a poll), then takes once more; on macOS and Linux, where
// the flock records no holder to wait on, *taken false at once.
STATUS enum status one_copy_os_wait(const char *full, str folder, uint32_t ms, struct one_copy_lock *lock, bool *taken,
                                    struct error *err);
// A lock the world this process took over from handed it (one_copy_handed): on Windows the
// mutex opened and kept, and this process recorded, when it exists and its record names from (or
// made, when it has gone since); on macOS and Linux the flock held through fd, the inherited
// descriptor, which is closed when it doesn't hold it. *taken false otherwise, nothing kept.
// status_failed with err when the OS refused.
STATUS enum status one_copy_os_take_handed(const char *full, uint32_t from, int fd, struct one_copy_lock *lock,
                                           bool *taken, struct error *err);
// Records this process as the holder of a lock it holds (Windows; nothing elsewhere).
void one_copy_os_record_self(const struct one_copy_lock *lock);
// Closes a handed descriptor no claim took (macOS, Linux; fd -1 is nothing).
void one_copy_os_close_fd(int fd);
// One-copy's own lock over its lists of held and handed locks, taken by no other code.
void one_copy_os_list_lock(void);
void one_copy_os_list_unlock(void);
// A copy of lock's descriptor sharing its flock, as a new build inherits it, for a test (-1 on
// Windows).
int one_copy_os_inherit(const struct one_copy_lock *lock);
// Lets the lock go.
void one_copy_os_release(struct one_copy_lock *lock);
// Whether the lock's holder is a copy that is running: on Windows, its recorded process is
// running and is this same program. Always false on macOS and Linux, where the flock records no
// holder.
bool one_copy_os_holder_running(const char *full);
// Brings the holder's window forward, restoring it if minimized; false when there is none.
bool one_copy_os_focus(const char *full);
// The process id the lock's holder recorded; false when none is recorded (always, off Windows).
bool one_copy_os_holder_pid(const char *full, uint32_t *pid);
#ifdef _WIN32
// A test's holder: the mutex, with pid recorded beside it when has_pid, as a holder that is
// starting (no id yet) or that died with its id since given to another process.
void one_copy_os_hold_as(const char *full, bool has_pid, uint32_t pid, struct one_copy_lock *lock);
#endif
// The lock file for full in folder (macOS, Linux), for a test to remove; into path
// (zero-terminated), false on Windows.
bool one_copy_os_lock_path(const char *full, str folder, char *path, size_t size);
// This process's id.
uint32_t one_copy_os_pid(void);
// A clock that only moves forward, in ms.
uint64_t one_copy_os_now_ms(void);
// Writes bytes to stderr as they are (no newline translation, as the Rust's eprintln).
void one_copy_os_stderr(const char *bytes, size_t len);

// ---- one_copy.c, for its tests ----

// name, with scope appended (empty for none), checked to be usable in a mutex name and a file
// name, into full (zero-terminated; size at least name.len + scope.len + 2). status_failed is a
// bad name, and err says which.
STATUS enum status one_copy_lock_name(str name, str scope, char *full, size_t size, struct error *err);
// Takes the lock called full, in folder; when another holds it and isn't seen running, waits up
// to wait_ms for it to go (one_copy_os_wait).
STATUS enum status one_copy_take_within(const char *full, str folder, uint32_t wait_ms, struct one_copy_lock *lock,
                                        enum one_copy_why *why, struct error *err);
// one_copy_claim with its wait as given.
STATUS enum status one_copy_claim_within(str name, struct one_copy_place place, uint32_t wait_ms,
                                         struct one_copy_lock *lock, enum one_copy_why *why, struct error *err);
// one_copy_claim_or_exit with its wait as given.
void one_copy_claim_or_exit_within(str name, struct one_copy_place place, uint32_t wait_ms);
bool one_copy_claim_or_say_within(str name, struct one_copy_place place, uint32_t wait_ms,
                                  struct one_copy_lock *lock);

#endif
