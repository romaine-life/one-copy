// The claim: a checked name, the scope, and the wait around the OS's lock (os.c).
#include "one_copy_os.h"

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

STATUS enum status one_copy_take_within(const char *full, str folder, uint32_t wait_ms, struct one_copy_lock *lock,
                                        enum one_copy_why *why, struct error *err) {
    // Empty until taken, so dropping a lock whose claim failed lets nothing go.
    *lock = (struct one_copy_lock){.fd = -1};
    bool taken = false;
    if (one_copy_os_take(full, folder, lock, &taken, err) != status_ok) {
        *why = one_copy_os;
        return status_failed;
    }
    if (!taken && wait_ms > 0 && !one_copy_os_holder_running(full) &&
        one_copy_os_wait(full, folder, wait_ms, lock, &taken, err) != status_ok) {
        *why = one_copy_os;
        return status_failed;
    }
    if (taken) {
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
    one_copy_os_release(lock);
}

bool one_copy_claim_or_say_within(str name, struct one_copy_place place, uint32_t wait_ms,
                                  struct one_copy_lock *lock) {
    enum one_copy_why why;
    struct error err;
    if (one_copy_claim_within(name, place, wait_ms, lock, &why, &err) == status_ok) {
        return true;
    }
    one_copy_os_stderr(name.ptr, name.len);
    if (why == one_copy_already_open) {
        static const char open[] = " is already open\n";
        one_copy_os_stderr(open, sizeof open - 1);
        return false;
    }
    static const char couldnt[] = ": couldn't check for another open copy (";
    static const char anyway[] = "); starting anyway\n";
    str text = error_text(&err);
    one_copy_os_stderr(couldnt, sizeof couldnt - 1);
    one_copy_os_stderr(text.ptr, text.len);
    one_copy_os_stderr(anyway, sizeof anyway - 1);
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
    bool focused = one_copy_os_focus(full);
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
