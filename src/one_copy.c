// The claim: a checked name, the scope, and the wait around the OS's lock (ix/platform's instance.h).
#include "one_copy_os.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

// The Rust's {:?} of a string into b: quoted, with \" \\ \t \r \n \0 and other control
// characters as \u{..} escaped.
static void one_copy_put_debug(struct buf *b, str s) {
    buf_put_byte(b, '"');
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        switch (c) {
        case '"':
            buf_put(b, STR("\\\""));
            break;
        case '\\':
            buf_put(b, STR("\\\\"));
            break;
        case '\t':
            buf_put(b, STR("\\t"));
            break;
        case '\r':
            buf_put(b, STR("\\r"));
            break;
        case '\n':
            buf_put(b, STR("\\n"));
            break;
        case '\0':
            buf_put(b, STR("\\0"));
            break;
        default:
            if (c < 0x20 || c == 0x7f) {
                buf_format(b, "\\u{%x}", (unsigned)c);
            } else {
                buf_put_byte(b, (char)c);
            }
            break;
        }
    }
    buf_put_byte(b, '"');
}

static bool one_copy_valid(str s) {
    if (s.len == 0 || str_eq(s, STR(".")) || str_eq(s, STR(".."))) {
        return false;
    }
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                  c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

// err's text: prefix, s as the Rust's {:?} writes it, then suffix.
static void one_copy_name_error(struct error *err, str prefix, str s, str suffix) {
    struct buf b;
    buf_init(&b, alloc_heap());
    buf_put(&b, prefix);
    one_copy_put_debug(&b, s);
    buf_put(&b, suffix);
    error_set(err, "%.*s", (int)b.len, b.ptr);
    buf_drop(&b);
}

STATUS enum status one_copy_lock_name(str name, str scope, char *full, size_t size, struct error *err) {
    if (!one_copy_valid(name)) {
        one_copy_name_error(err, STR(""), name, STR(" isn't a usable name: use letters, digits, '.', '_' and '-'"));
        return status_failed;
    }
    if (scope.len > 0 && !one_copy_valid(scope)) {
        one_copy_name_error(err, STR("scope "), scope, STR(" isn't usable: use letters, digits, '.', '_' and '-'"));
        return status_failed;
    }
    if (name.len + scope.len + 2 > size) {
        fault("one-copy: a lock name's buffer of %zu bytes holds no %zu-byte name", size, name.len + scope.len + 2);
    }
    memcpy(full, name.ptr, name.len);
    size_t n = name.len;
    if (scope.len > 0) {
        full[n++] = '-';
        memcpy(&full[n], scope.ptr, scope.len);
        n += scope.len;
    }
    full[n] = '\0';
    return status_ok;
}

// ---- the locks this process holds, and those a world it took over from handed it (ORD-1047)
//
// Fixed lists, so nothing is left allocated by a lock held for the process's life (kb
// c-world-verification), under one-copy's own lock, taken by no other code.

enum : size_t {
    list_max = 32,       // locks one process holds, or was handed, at once
    list_name_max = 128, // a whole name's bytes, its zero included
};

struct held_lock {
    bool used;
    char full[list_name_max];
    struct one_copy_lock lock; // its handles' values: the caller's struct may be gone
};

struct handed_lock {
    bool used;
    char full[list_name_max];
    int fd;
    uint32_t from;
};

static struct held_lock held[list_max];
static struct handed_lock handed[list_max];
static struct platform_mutex one_copy_list_mu = PLATFORM_MUTEX_INIT;

// Whether a and b are one held lock: the same mutex (Windows) or descriptor (macOS, Linux).
static bool same_lock(const struct one_copy_lock *a, const struct one_copy_lock *b) {
    return (a->os.handles[0] != nullptr && a->os.handles[0] == b->os.handles[0]) ||
           (a->os.fd >= 0 && a->os.fd == b->os.fd);
}

// A lock just taken, listed. One that doesn't fit isn't listed, and a move doesn't hand it on.
static void held_add(const char *full, const struct one_copy_lock *lock) {
    size_t n = strlen(full);
    if (n >= list_name_max) {
        return;
    }
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max; i++) {
        if (!held[i].used) {
            held[i].used = true;
            memcpy(held[i].full, full, n + 1);
            held[i].lock = *lock;
            break;
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
}

static void held_remove(const struct one_copy_lock *lock) {
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max; i++) {
        if (held[i].used && same_lock(&held[i].lock, lock)) {
            held[i] = (struct held_lock){0};
            break;
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
}

// The handed lock named full, taken off the list into *out: false when none was handed.
static bool handed_take(const char *full, struct handed_lock *out) {
    bool found = false;
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max && !found; i++) {
        if (handed[i].used && strcmp(handed[i].full, full) == 0) {
            *out = handed[i];
            handed[i] = (struct handed_lock){0};
            found = true;
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
    return found;
}

void one_copy_each_held(void (*each)(void *ctx, str full, int fd), void *ctx) {
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max; i++) {
        if (held[i].used) {
            each(ctx, str_from(held[i].full), held[i].lock.os.fd);
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
}

void one_copy_handed(str full, int fd, uint32_t from) {
    if (full.len >= list_name_max) {
        platform_instance_close_fd(fd);
        return;
    }
    bool kept = false;
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max && !kept; i++) {
        if (!handed[i].used) {
            handed[i] = (struct handed_lock){.used = true, .fd = fd, .from = from};
            memcpy(handed[i].full, full.ptr, full.len);
            handed[i].full[full.len] = '\0';
            kept = true;
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
    if (!kept) {
        platform_instance_close_fd(fd);
    }
}

void one_copy_handed_clear(void) {
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max; i++) {
        if (handed[i].used) {
            platform_instance_close_fd(handed[i].fd);
            handed[i] = (struct handed_lock){0};
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
}

void one_copy_hand_back(void) {
    platform_mutex_lock(&one_copy_list_mu);
    for (size_t i = 0; i < list_max; i++) {
        if (held[i].used) {
            platform_instance_record_self(&held[i].lock.os);
        }
    }
    platform_mutex_unlock(&one_copy_list_mu);
}

// ---- the claim

STATUS enum status one_copy_take_within(const char *full, str folder, uint32_t wait_ms, struct one_copy_lock *lock,
                                        enum one_copy_why *why, struct error *err) {
    // Empty until taken, so dropping a lock whose claim failed lets nothing go.
    *lock = (struct one_copy_lock){.os = {.fd = -1}};
    bool taken = false;
    // Handed by the world this one took over from: taken over while that world still holds it.
    struct handed_lock h;
    if (handed_take(full, &h) &&
        platform_instance_take_handed(full, h.from, h.fd, &lock->os, &taken, err) != status_ok) {
        *why = one_copy_os;
        return status_failed;
    }
    if (!taken && platform_instance_take(full, folder, &lock->os, &taken, err) != status_ok) {
        *why = one_copy_os;
        return status_failed;
    }
    if (!taken && wait_ms > 0 && !platform_instance_holder_running(full) &&
        platform_instance_wait(full, folder, wait_ms, &lock->os, &taken, err) != status_ok) {
        *why = one_copy_os;
        return status_failed;
    }
    if (taken) {
        held_add(full, lock);
        return status_ok;
    }
    *why = one_copy_already_open;
    error_set(err, "already open");
    return status_failed;
}

// The full lock name of name, with the scope appended when it isn't empty, grabbed from the heap;
// *size is what to drop.
STATUS static enum status one_copy_full_name(str name, str scope, char **full, size_t *size, struct error *err) {
    *size = name.len + scope.len + 2;
    *full = ALLOC(alloc_heap(), char, *size);
    if (one_copy_lock_name(name, scope, *full, *size, err) != status_ok) {
        ALLOC_DROP(alloc_heap(), *full, *size);
        *full = nullptr;
        return status_failed;
    }
    return status_ok;
}

STATUS enum status one_copy_claim_within(str name, struct one_copy_place place, uint32_t wait_ms,
                                         struct one_copy_lock *lock, enum one_copy_why *why, struct error *err) {
    char *full;
    size_t size;
    if (one_copy_full_name(name, place.scope, &full, &size, err) != status_ok) {
        *why = one_copy_bad_name;
        return status_failed;
    }
    enum status got = one_copy_take_within(full, place.folder, wait_ms, lock, why, err);
    ALLOC_DROP(alloc_heap(), full, size);
    return got;
}

STATUS enum status one_copy_claim(str name, struct one_copy_place place, struct one_copy_lock *lock,
                                  enum one_copy_why *why, struct error *err) {
    return one_copy_claim_within(name, place, one_copy_retry_ms, lock, why, err);
}

void one_copy_drop(struct one_copy_lock *lock) {
    // Off the list first: a descriptor's number is free for reuse once closed.
    held_remove(lock);
    platform_instance_release(&lock->os);
}

bool one_copy_claim_or_say_within(str name, struct one_copy_place place, uint32_t wait_ms,
                                  struct one_copy_lock *lock) {
    enum one_copy_why why;
    struct error err;
    if (one_copy_claim_within(name, place, wait_ms, lock, &why, &err) == status_ok) {
        return true;
    }
    platform_process_stderr(name);
    if (why == one_copy_already_open) {
        static const char open[] = " is already open\n";
        platform_process_stderr((str){open, sizeof open - 1});
        return false;
    }
    static const char couldnt[] = ": couldn't check for another open copy (";
    static const char anyway[] = "); starting anyway\n";
    str text = error_text(&err);
    platform_process_stderr((str){couldnt, sizeof couldnt - 1});
    platform_process_stderr(text);
    platform_process_stderr((str){anyway, sizeof anyway - 1});
    return true;
}

bool one_copy_claim_or_say(str name, struct one_copy_place place, struct one_copy_lock *lock) {
    return one_copy_claim_or_say_within(name, place, one_copy_retry_ms, lock);
}

void one_copy_claim_or_exit_within(str name, struct one_copy_place place, uint32_t wait_ms) {
    struct one_copy_lock lock; // held for the process's life
    if (!one_copy_claim_or_say_within(name, place, wait_ms, &lock)) {
        exit(1);
    }
}

void one_copy_claim_or_exit(str name, struct one_copy_place place) {
    one_copy_claim_or_exit_within(name, place, one_copy_retry_ms);
}

bool one_copy_focus_running(str name, struct one_copy_place place) {
    char *full;
    size_t size;
    struct error err;
    if (one_copy_full_name(name, place.scope, &full, &size, &err) != status_ok) {
        return false;
    }
    bool focused = platform_instance_focus(full);
    ALLOC_DROP(alloc_heap(), full, size);
    return focused;
}

STATUS enum status one_copy_claim_or_focus(str name, struct one_copy_place place, struct error *err) {
    struct one_copy_lock lock;
    enum one_copy_why why;
    if (one_copy_claim(name, place, &lock, &why, err) == status_ok) {
        return status_ok; // held for the process's life
    }
    if (why == one_copy_already_open) {
        (void)one_copy_focus_running(name, place);
        exit(0);
    }
    return status_failed;
}
