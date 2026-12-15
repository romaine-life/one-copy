// house: os
// The Rust's tests, carried over onto the builder's harness (<test_harness.h>): a name claimed twice and
// the second refused, released and taken, a scope giving a separate lock, and copies of this
// program (CHILD and RUN_CHILD) to see claim_or_exit print its line and exit 1, and a lock freed
// when its holder ends without letting it go, by exiting or by dying. On Windows also the holder's
// recorded process id, a running holder answered at once, and a holder not seen running with
// nothing to wait on answered at once. A move's hand-over (ORD-1047) in one process: a handed lock
// taken over, one no claim took let go, and on Windows one someone else holds refused and the old
// world recorded again. Nothing opens a window, and on macOS and Linux no lock file outlives the run.
//
// This program and the copies RUN_CHILD starts run in the same folder, so they agree on every
// lock's name without being told it. It finds that folder through the OS, so this file is marked
// as an OS file.
#include "../src/one_copy_os.h"

#include <test_harness.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

// The folder lock files go in on macOS and Linux: under the working folder, where the builder runs the
// test.
#define TEST_FOLDER "one-copy-test-locks"

// ---- names and places ----

static struct one_copy_place test_place(str scope) {
    return (struct one_copy_place){.scope = scope, .folder = STR(TEST_FOLDER)};
}

// What sets this run's names apart from another checkout's run on the same PC: on Windows, where
// a mutex's name is the session's, the working folder's FNV-1a; elsewhere the lock files are in
// the working folder already.
static uint64_t test_tag(void) {
    uint64_t h = 0xcbf29ce484222325U;
#ifdef _WIN32
    wchar_t dir[4096];
    DWORD len = GetCurrentDirectoryW(4096, dir);
    for (DWORD i = 0; i < len && i < 4096; i++) {
        h = (h ^ (uint64_t)dir[i]) * 0x100000001b3U;
    }
#endif
    return h;
}

// A test's lock name, "test-<tag>-<what>", the same in this program and in its copies.
static const char *test_name(char *out, size_t size, const char *what) {
    snprintf(out, size, "test-%016llx-%s", (unsigned long long)test_tag(), what);
    return out;
}

// On macOS and Linux, the lock file of full goes, and the folder once it is empty.
static void test_clean(const char *full) {
    char path[4608];
    if (one_copy_os_lock_path(full, STR(TEST_FOLDER), path, sizeof path)) {
        (void)remove(path);
    }
    (void)remove(TEST_FOLDER);
}

STATUS static enum status test_take(const char *full, uint32_t wait_ms, struct one_copy_lock *lock,
                                     enum one_copy_why *why) {
    struct error err;
    enum status got = one_copy_take_within(full, STR(TEST_FOLDER), wait_ms, lock, why, &err);
    if (got != status_ok && *why != one_copy_already_open) {
        printf("  take %s: %s\n", full, err.text);
    }
    return got;
}

// ---- the copies ----

CHILD(claim_or_exit) {
    char name[160];
    one_copy_claim_or_exit_within(str_from(test_name(name, sizeof name, "second-copy")), test_place(STR("")), 0);
}

CHILD(claim_or_exit_scoped) {
    char name[160];
    one_copy_claim_or_exit_within(str_from(test_name(name, sizeof name, "scope-place")), test_place(STR("throwaway")),
                                  0);
}

// Claims, and returns without letting go: the lock goes with the process.
CHILD(hold_and_exit) {
    char name[160];
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    if (one_copy_claim_within(str_from(test_name(name, sizeof name, "exit")), test_place(STR("")), 0, &lock, &why,
                              &err) != status_ok) {
        printf("claim: %s\n", err.text);
    }
}

// Claims, and dies holding it, as a copy tmux's respawn-pane -k terminates.
CHILD(hold_and_die) {
    char name[160];
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    if (one_copy_claim_within(str_from(test_name(name, sizeof name, "died")), test_place(STR("")), 0, &lock, &why,
                              &err) != status_ok) {
        printf("claim: %s\n", err.text);
        return;
    }
    fflush(stdout);
    abort();
}

// ---- the tests ----

TEST(a_second_claim_is_refused_until_released) {
    char name[160];
    test_name(name, sizeof name, "second");
    struct one_copy_lock lock, again;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    CHECK_EQ(why, one_copy_already_open);
    // A refused claim holds nothing: dropping it leaves the held lock where it is.
    one_copy_drop(&again);
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    one_copy_drop(&lock);
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    one_copy_drop(&lock);
    test_clean(name);
}

TEST(the_scope_gives_a_separate_lock) {
    char name[160];
    test_name(name, sizeof name, "scope");
    struct one_copy_lock unscoped, scoped, again, another;
    enum one_copy_why why;
    struct error err;
    CHECK_EQ(one_copy_claim_within(str_from(name), test_place(STR("")), 0, &unscoped, &why, &err), status_ok);
    CHECK_EQ(one_copy_claim_within(str_from(name), test_place(STR("throwaway")), 0, &scoped, &why, &err), status_ok);
    CHECK_EQ(one_copy_claim_within(str_from(name), test_place(STR("throwaway")), 0, &again, &why, &err),
             status_failed);
    CHECK_EQ(why, one_copy_already_open);
    CHECK_EQ(one_copy_claim_within(str_from(name), test_place(STR("another")), 0, &another, &why, &err), status_ok);
    one_copy_drop(&another);
    one_copy_drop(&scoped);
    one_copy_drop(&unscoped);
    char full[200];
    test_clean(name);
    snprintf(full, sizeof full, "%s-throwaway", name);
    test_clean(full);
    snprintf(full, sizeof full, "%s-another", name);
    test_clean(full);
}

// A scoped copy runs beside an unscoped one.
TEST(the_scope_comes_from_the_place) {
    char name[160], full[200];
    test_name(name, sizeof name, "scope-place");
    struct one_copy_lock held;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &held, &why), status_ok);
    struct test_harness_end end = RUN_CHILD(claim_or_exit_scoped);
    CHECK(end.ok);
    CHECK_EQ(end.output.len, 0);
    one_copy_drop(&held);
    test_clean(name);
    snprintf(full, sizeof full, "%s-throwaway", name);
    test_clean(full);
}

TEST(a_second_copy_prints_its_line_and_exits) {
    char name[160], want[200];
    test_name(name, sizeof name, "second-copy");
    struct one_copy_lock lock;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    struct test_harness_end end = RUN_CHILD(claim_or_exit);
    CHECK(end.exited);
    CHECK_EQ(end.code, 1);
    snprintf(want, sizeof want, "%s is already open\n", name);
    CHECK_STR_EQ(end.output, str_from(want));
    one_copy_drop(&lock);
    end = RUN_CHILD(claim_or_exit); // the only copy
    CHECK(end.ok);
    CHECK_EQ(end.output.len, 0);
    test_clean(name);
}

// In the world's one process an app's second copy is refused without the process ending, and the
// app's lock, let go when its run ends, lets the next run take it.
TEST(claim_or_say_refuses_a_second_copy_in_this_process_and_lets_go) {
    char name[160];
    test_name(name, sizeof name, "say");
    struct one_copy_lock first, second;
    CHECK(one_copy_claim_or_say_within(str_from(name), test_place(STR("")), 0, &first));
    CHECK(!one_copy_claim_or_say_within(str_from(name), test_place(STR("")), 0, &second));
    one_copy_drop(&first);
    CHECK(one_copy_claim_or_say_within(str_from(name), test_place(STR("")), 0, &second));
    one_copy_drop(&second);
    test_clean(name);
}

TEST(a_lock_goes_with_its_process) {
    char name[160];
    test_name(name, sizeof name, "exit");
    struct test_harness_end end = RUN_CHILD(hold_and_exit);
    CHECK(end.ok);
    CHECK_EQ(end.output.len, 0);
    struct one_copy_lock lock;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    one_copy_drop(&lock);
    test_clean(name);
}

// tmux respawn-pane -k's update: the old copy is terminated holding the lock, and the new one's
// claim takes it.
TEST(a_claim_after_its_holder_died_takes_the_lock) {
    char name[160];
    test_name(name, sizeof name, "died");
    struct test_harness_end end = RUN_CHILD(hold_and_die);
    CHECK(!end.ok);
    CHECK_NOT_CONTAINS(end.output, "claim:");
    struct one_copy_lock lock;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, one_copy_retry_ms, &lock, &why), status_ok);
    one_copy_drop(&lock);
    test_clean(name);
}

TEST(names_are_checked) {
    static const char *bad[] = {"", ".", "..", "a/b", "a\\b", "a b", "tuner:1"};
    char full[64];
    struct error err;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(one_copy_lock_name(str_from(bad[i]), STR(""), full, sizeof full, &err), status_failed);
    }
    CHECK_EQ(one_copy_lock_name(STR("tuner"), STR("a/b"), full, sizeof full, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("scope \"a/b\" isn't usable: use letters, digits, '.', '_' and '-'"));
    CHECK_EQ(one_copy_lock_name(STR("a b"), STR(""), full, sizeof full, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("\"a b\" isn't a usable name: use letters, digits, '.', '_' and '-'"));
    CHECK_EQ(one_copy_lock_name(STR("a\tb"), STR(""), full, sizeof full, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("\"a\\tb\" isn't a usable name: use letters, digits, '.', '_' and '-'"));
    CHECK_EQ(one_copy_lock_name(STR("tuner"), STR(""), full, sizeof full, &err), status_ok);
    CHECK_CSTR_EQ(full, "tuner");
    CHECK_EQ(one_copy_lock_name(STR("tuner"), STR("t1"), full, sizeof full, &err), status_ok);
    CHECK_CSTR_EQ(full, "tuner-t1");
}

TEST(nothing_to_focus_when_nobody_holds_the_lock) {
    char name[160];
    CHECK(!one_copy_os_focus(test_name(name, sizeof name, "focus")));
}

// ---- the move (ORD-1047): a world hands its locks to the new build, whose claim takes them over

struct seen_held {
    const char *full;
    bool found;
    int fd;
};

static void see_held(void *ctx, str full, int fd) {
    struct seen_held *seen = ctx;
    if (str_eq(full, str_from(seen->full))) {
        seen->found = true;
        seen->fd = fd;
    }
}

static bool test_held(const char *full, int *fd) {
    struct seen_held seen = {.full = full, .found = false, .fd = -1};
    one_copy_each_held(see_held, &seen);
    *fd = seen.fd;
    return seen.found;
}

// The old world and the new are this one process here: the lock handed is the one this test holds,
// its descriptor inherited as a copy that shares its flock (macOS, Linux).
TEST(a_handed_lock_is_taken_over_while_its_holder_still_holds_it) {
    char name[160];
    test_name(name, sizeof name, "handed");
    struct one_copy_lock old, taken, again;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &old, &why), status_ok);
    int fd = -2;
    CHECK(test_held(name, &fd));
    CHECK_EQ(fd, old.fd);
    one_copy_handed(str_from(name), one_copy_os_inherit(&old), one_copy_os_pid());
    CHECK_EQ(test_take(name, 0, &taken, &why), status_ok);
    // Handed once: a second copy is refused, while either holds it.
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    CHECK_EQ(why, one_copy_already_open);
    one_copy_drop(&old);
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    CHECK(test_held(name, &fd));
    one_copy_drop(&taken);
    CHECK(!test_held(name, &fd));
    CHECK_EQ(test_take(name, 0, &again, &why), status_ok);
    one_copy_drop(&again);
    test_clean(name);
}

// A handed lock no claim took, once the old world has gone, is let go: a claim is answered as any.
TEST(what_no_claim_took_is_let_go) {
    char name[160];
    test_name(name, sizeof name, "unclaimed");
    struct one_copy_lock old, lock;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &old, &why), status_ok);
    one_copy_handed(str_from(name), one_copy_os_inherit(&old), one_copy_os_pid());
    one_copy_handed_clear();
    CHECK_EQ(test_take(name, 0, &lock, &why), status_failed);
    CHECK_EQ(why, one_copy_already_open);
    one_copy_drop(&old);
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    one_copy_drop(&lock);
    test_clean(name);
}

// Handed, but the old world had let it go before the claim: the claim takes it as new.
TEST(a_handed_lock_let_go_since_is_taken_as_new) {
    char name[160];
    test_name(name, sizeof name, "let-go");
    struct one_copy_lock old, lock, again;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &old, &why), status_ok);
    int fd = one_copy_os_inherit(&old);
    one_copy_drop(&old);
#ifndef _WIN32
    one_copy_os_close_fd(fd); // the old world's open file is gone with it
    fd = -1;
#endif
    one_copy_handed(str_from(name), fd, one_copy_os_pid());
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    one_copy_drop(&lock);
    test_clean(name);
}

#ifdef _WIN32

TEST(the_holder_records_its_process_id) {
    char name[160];
    test_name(name, sizeof name, "pid");
    uint32_t pid = 0;
    CHECK(!one_copy_os_holder_pid(name, &pid));
    struct one_copy_lock lock, again;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    CHECK_EQ(test_take(name, 0, &again, &why), status_failed);
    CHECK(one_copy_os_holder_pid(name, &pid));
    CHECK_EQ(pid, one_copy_os_pid());
    one_copy_drop(&lock);
    CHECK(!one_copy_os_holder_pid(name, &pid));
}

// A second copy of a running app is told at once, not after the 5-second wait. The bound is
// generous: the answer takes milliseconds.
TEST(a_running_holder_is_answered_at_once) {
    char name[160];
    test_name(name, sizeof name, "running");
    struct one_copy_lock lock, again;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    uint64_t start = one_copy_os_now_ms();
    CHECK_EQ(test_take(name, one_copy_retry_ms, &again, &why), status_failed);
    uint64_t took = one_copy_os_now_ms() - start;
    CHECK_EQ(why, one_copy_already_open);
    CHECK_LT(took, 1500);
    one_copy_drop(&lock);
}

// A holder the claim can't see running, with no process to wait on: one that hasn't recorded its
// id yet, and one whose recorded id no process has. Each is answered at once, and its lock taken
// once it goes.
TEST(a_holder_with_nothing_to_wait_on_is_answered_at_once) {
    static const struct {
        const char *what;
        bool has_pid;
        uint32_t pid;
    } cases[] = {{"no-id", false, 0}, {"no-process", true, 0xfffffff0U}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char name[160];
        test_name(name, sizeof name, cases[i].what);
        struct one_copy_lock held, lock;
        enum one_copy_why why;
        one_copy_os_hold_as(name, cases[i].has_pid, cases[i].pid, &held);
        uint64_t start = one_copy_os_now_ms();
        CHECK_EQ(test_take(name, one_copy_retry_ms, &lock, &why), status_failed);
        uint64_t took = one_copy_os_now_ms() - start;
        CHECK_EQ(why, one_copy_already_open);
        CHECK_LT(took, 1500);
        one_copy_os_release(&held);
        CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
        one_copy_drop(&lock);
    }
}

// The lock was handed, but a copy outside the world holds it now (its record names another
// process): it isn't taken over, and the claim is answered as any.
TEST(a_handed_lock_someone_else_holds_is_refused) {
    char name[160];
    test_name(name, sizeof name, "outsider");
    struct one_copy_lock outsider, lock;
    enum one_copy_why why;
    one_copy_os_hold_as(name, true, 0xfffffff0U, &outsider);
    one_copy_handed(str_from(name), -1, one_copy_os_pid());
    CHECK_EQ(test_take(name, 0, &lock, &why), status_failed);
    CHECK_EQ(why, one_copy_already_open);
    one_copy_os_release(&outsider);
}

// A new build that took a lock over recorded itself; the move failed, and the old world records
// itself again.
TEST(a_failed_move_records_the_old_world_again) {
    char name[160];
    test_name(name, sizeof name, "hand-back");
    struct one_copy_lock lock, new_build;
    enum one_copy_why why;
    CHECK_EQ(test_take(name, 0, &lock, &why), status_ok);
    one_copy_os_hold_as(name, true, 0xfffffff0U, &new_build);
    one_copy_os_release(&new_build);
    uint32_t pid = 0;
    CHECK(one_copy_os_holder_pid(name, &pid));
    CHECK_EQ(pid, 0xfffffff0U);
    one_copy_hand_back();
    CHECK(one_copy_os_holder_pid(name, &pid));
    CHECK_EQ(pid, one_copy_os_pid());
    one_copy_drop(&lock);
}

#endif
