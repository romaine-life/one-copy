// one-copy's own pieces: what its tests reach below the public calls. The OS's part of the lock is
// ix/platform's (platform/instance.h).
#ifndef ONE_COPY_OS_H
#define ONE_COPY_OS_H

#include <stddef.h>
#include <stdint.h>

#include "one_copy.h"

// How long a claim waits for a lock whose holder isn't seen running, in ms.
enum : uint32_t {
    one_copy_retry_ms = 5000,
};

// ---- one_copy.c, for its tests ----

// name, with scope appended (empty for none), checked to be usable in a mutex name and a file
// name, into full (zero-terminated; size at least name.len + scope.len + 2). status_failed is a
// bad name, and err says which.
STATUS enum status one_copy_lock_name(str name, str scope, char *full, size_t size, struct error *err);
// Takes the lock called full, in folder; when another holds it and isn't seen running, waits up
// to wait_ms for it to go (platform_instance_wait).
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
