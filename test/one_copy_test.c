// house: os
// The Rust's tests, carried over: a name claimed twice and the second refused, released and
// taken, ONE_COPY_SCOPE giving a separate lock, and child processes: to see claim_or_exit print
// its line and exit 1, a lock freed when its holder exits without letting it go, and a claim made
// the moment its holder is terminated take the lock, as tmux's respawn does. On Windows also the
// holder's recorded process id, a running child holder answered in under 1.5 seconds, and a
// holder not seen running waited for and its lock taken once it goes. Every name is unique to the
// run, and on macOS and Linux no lock file outlives it. Nothing opens a window.
//
// The child processes are this program again: ONE_COPY_TEST_CHILD says what it does with the
// name in ONE_COPY_TEST_NAME. Starting and ending them is OS work, so this file is marked as one.
#include "../src/one_copy_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// What a hold child prints once it holds the lock.
#define ONE_COPY_TEST_HELD "one-copy-test-held"

// ---- names ----

struct name {
    char text[128];
    char scoped[4][160]; // the scoped names made from it, whose lock files go at the end
    size_t scopes;
};

static void name_new(struct name *n, const char *test) {
    snprintf(n->text, sizeof n->text, "test-%s-%lu", test, (unsigned long)one_copy_os_pid());
    n->scopes = 0;
}

static const char *name_scoped(struct name *n, const char *scope) {
    struct error err;
    char *full = n->scoped[n->scopes++];
    ONE_COPY_CHECK(one_copy_lock_name(str_from(n->text), str_from(scope), full, 160, &err) == status_ok);
    return full;
}

// On macOS and Linux, the name's lock files are removed.
static void name_end(struct name *n) {
    char path[4608];
    if (one_copy_os_lock_path(n->text, path, sizeof path)) {
        (void)remove(path);
    }
    for (size_t i = 0; i < n->scopes; i++) {
        if (one_copy_os_lock_path(n->scoped[i], path, sizeof path)) {
            (void)remove(path);
        }
    }
}

static bool must_take(const char *full, struct one_copy_lock *lock) {
    enum one_copy_why why;
    struct error err;
    if (one_copy_take_within(full, 0, lock, &why, &err) != status_ok) {
        fprintf(stderr, "claim %s: %s\n", full, err.text);
        return false;
    }
    return true;
}

static bool refused(const char *full) {
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    if (one_copy_take_within(full, 0, &lock, &why, &err) == status_ok) {
        one_copy_drop(&lock);
        return false;
    }
    return why == one_copy_already_open;
}

// ---- child processes ----

#ifdef _WIN32

struct child {
    HANDLE process;
    HANDLE in;  // its stdin, written here
    HANDLE out; // its stdout or stderr, read here
    uint32_t pid;
};

static void set_env(const char *name, const char *value) {
    SetEnvironmentVariableA(name, value);
}

// Starts this program (or command, when given) with the environment set by set_env; its stdin a
// pipe when in, and its stdout (or with err its stderr) a pipe when out.
static struct child child_start(const char *command, bool in, bool out, bool err) {
    struct child c = {};
    SECURITY_ATTRIBUTES inherit = {.nLength = sizeof inherit, .bInheritHandle = TRUE};
    HANDLE child_in = GetStdHandle(STD_INPUT_HANDLE), child_out = GetStdHandle(STD_OUTPUT_HANDLE),
           child_err = GetStdHandle(STD_ERROR_HANDLE);
    if (in) {
        CreatePipe(&child_in, &c.in, &inherit, 0);
        SetHandleInformation(c.in, HANDLE_FLAG_INHERIT, 0);
    }
    if (out) {
        HANDLE write;
        CreatePipe(&c.out, &write, &inherit, 0);
        SetHandleInformation(c.out, HANDLE_FLAG_INHERIT, 0);
        if (err) {
            child_err = write;
        } else {
            child_out = write;
        }
    }
    wchar_t line[32768];
    if (command != nullptr) {
        MultiByteToWideChar(CP_UTF8, 0, command, -1, line, 32768);
    } else {
        wchar_t exe[32768];
        GetModuleFileNameW(nullptr, exe, 32768);
        swprintf(line, 32768, L"\"%ls\"", exe);
    }
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES};
    si.hStdInput = child_in;
    si.hStdOutput = child_out;
    si.hStdError = child_err;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(nullptr, line, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "start the child: error %lu\n", (unsigned long)GetLastError());
        abort();
    }
    CloseHandle(pi.hThread);
    c.process = pi.hProcess;
    c.pid = pi.dwProcessId;
    if (in) {
        CloseHandle(child_in);
    }
    if (out) {
        CloseHandle(err ? child_err : child_out);
    }
    return c;
}

// Reads what the child writes to its pipe, to the end or until it holds stop.
static size_t child_read(struct child *c, char *buf, size_t size, const char *stop) {
    size_t n = 0;
    DWORD got;
    while (n + 1 < size && ReadFile(c->out, buf + n, (DWORD)(size - 1 - n), &got, nullptr) && got > 0) {
        n += got;
        buf[n] = '\0';
        if (stop != nullptr && strstr(buf, stop) != nullptr) {
            break;
        }
    }
    buf[n] = '\0';
    return n;
}

static int child_wait(struct child *c) {
    WaitForSingleObject(c->process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(c->process, &code);
    return (int)code;
}

static void child_kill(struct child *c) {
    TerminateProcess(c->process, 1);
}

static void child_end(struct child *c) {
    TerminateProcess(c->process, 1);
    WaitForSingleObject(c->process, INFINITE);
    CloseHandle(c->process);
    if (c->in != nullptr) {
        CloseHandle(c->in);
    }
    if (c->out != nullptr) {
        CloseHandle(c->out);
    }
}

#else

struct child {
    pid_t pid;
    int in;
    int out;
};

static void set_env(const char *name, const char *value) {
    setenv(name, value, 1);
}

static struct child child_start(const char *command, bool in, bool out, bool err) {
    (void)command;
    struct child c = {.in = -1, .out = -1};
    int in_pipe[2] = {-1, -1}, out_pipe[2] = {-1, -1};
    if ((in && pipe(in_pipe) != 0) || (out && pipe(out_pipe) != 0)) {
        abort();
    }
    c.pid = fork();
    if (c.pid == 0) {
        if (in) {
            dup2(in_pipe[0], 0);
            close(in_pipe[0]);
            close(in_pipe[1]);
        }
        if (out) {
            dup2(out_pipe[1], err ? 2 : 1);
            close(out_pipe[0]);
            close(out_pipe[1]);
        }
        char *argv[] = {"one_copy_test", nullptr};
        execv("/proc/self/exe", argv);
        _exit(127);
    }
    if (in) {
        close(in_pipe[0]);
        c.in = in_pipe[1];
    }
    if (out) {
        close(out_pipe[1]);
        c.out = out_pipe[0];
    }
    return c;
}

static size_t child_read(struct child *c, char *buf, size_t size, const char *stop) {
    size_t n = 0;
    ssize_t got;
    while (n + 1 < size && (got = read(c->out, buf + n, size - 1 - n)) > 0) {
        n += (size_t)got;
        buf[n] = '\0';
        if (stop != nullptr && strstr(buf, stop) != nullptr) {
            break;
        }
    }
    buf[n] = '\0';
    return n;
}

static int child_wait(struct child *c) {
    int status = 0;
    waitpid(c->pid, &status, 0);
    c->pid = 0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void child_kill(struct child *c) {
    kill(c->pid, SIGKILL);
}

static void child_end(struct child *c) {
    if (c->pid > 0) {
        kill(c->pid, SIGKILL);
        waitpid(c->pid, nullptr, 0);
    }
    if (c->in >= 0) {
        close(c->in);
    }
    if (c->out >= 0) {
        close(c->out);
    }
}

#endif

static void set_child(const char *mode, const char *name, const char *scope) {
    set_env("ONE_COPY_TEST_CHILD", mode);
    set_env("ONE_COPY_TEST_NAME", name);
    set_env(ONE_COPY_SCOPE_VARIABLE, scope);
}

static void unset_child(void) {
#ifdef _WIN32
    SetEnvironmentVariableA("ONE_COPY_TEST_CHILD", nullptr);
    SetEnvironmentVariableA("ONE_COPY_TEST_NAME", nullptr);
    SetEnvironmentVariableA(ONE_COPY_SCOPE_VARIABLE, nullptr);
#else
    unsetenv("ONE_COPY_TEST_CHILD");
    unsetenv("ONE_COPY_TEST_NAME");
    unsetenv(ONE_COPY_SCOPE_VARIABLE);
#endif
}

// This program as a child holding the lock name, once it holds it.
static struct child start_holder(const char *name) {
    set_child("hold", name, "");
    struct child c = child_start(nullptr, true, true, false);
    unset_child();
    char out[4096];
    child_read(&c, out, sizeof out, ONE_COPY_TEST_HELD);
    ONE_COPY_CHECK(strstr(out, ONE_COPY_TEST_HELD) != nullptr);
    return c;
}

// This program as a child in mode, with scope as ONE_COPY_SCOPE: its exit code and stderr.
static int run_child(const char *mode, const char *name, const char *scope, char *err, size_t size) {
    set_child(mode, name, scope);
    struct child c = child_start(nullptr, false, true, true);
    unset_child();
    child_read(&c, err, size, nullptr);
    int code = child_wait(&c);
    child_end(&c);
    return code;
}

// What the child does, when this program is one.
static int child_main(const char *mode) {
    const char *name = getenv("ONE_COPY_TEST_NAME");
    if (name == nullptr) {
        return 2;
    }
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    if (strcmp(mode, "claim-or-exit") == 0) {
        one_copy_claim_or_exit_within(str_from(name), 0);
    } else if (strcmp(mode, "hold-and-exit") == 0) {
        // Without a drop: the lock goes with the process.
        if (one_copy_claim_within(str_from(name), 0, &lock, &why, &err) != status_ok) {
            return 3;
        }
    } else if (strcmp(mode, "hold") == 0) {
        // Holds the lock, says so, and runs until the test ends it.
        if (one_copy_claim_within(str_from(name), 0, &lock, &why, &err) != status_ok) {
            return 3;
        }
        printf("%s\n", ONE_COPY_TEST_HELD);
        fflush(stdout);
        (void)getchar();
    } else if (strcmp(mode, "nothing") != 0) {
        return 4;
    }
    return 0;
}

// ---- the tests ----

static void a_second_claim_is_refused_until_released(void) {
    struct name name;
    name_new(&name, "second");
    struct one_copy_lock lock;
    ONE_COPY_CHECK(must_take(name.text, &lock));
    ONE_COPY_CHECK(refused(name.text));
    one_copy_drop(&lock);
    ONE_COPY_CHECK(must_take(name.text, &lock));
    one_copy_drop(&lock);
    name_end(&name);
}

static void the_scope_gives_a_separate_lock(void) {
    struct name name;
    name_new(&name, "scope");
    struct one_copy_lock unscoped, scoped, another;
    ONE_COPY_CHECK(must_take(name.text, &unscoped));
    const char *throwaway = name_scoped(&name, "throwaway");
    ONE_COPY_CHECK(must_take(throwaway, &scoped));
    ONE_COPY_CHECK(refused(throwaway));
    ONE_COPY_CHECK(must_take(name_scoped(&name, "another"), &another));
    one_copy_drop(&another);
    one_copy_drop(&scoped);
    one_copy_drop(&unscoped);
    name_end(&name);
}

static void the_scope_comes_from_one_copy_scope(void) {
    struct name name;
    name_new(&name, "scope-variable");
    struct one_copy_lock held;
    ONE_COPY_CHECK(must_take(name.text, &held));
    (void)name_scoped(&name, "throwaway");
    char err[1024];
    int code = run_child("claim-or-exit", name.text, "throwaway", err, sizeof err);
    ONE_COPY_CHECK(code == 0 && err[0] == '\0'); // a scoped copy beside an unscoped one
    one_copy_drop(&held);
    name_end(&name);
}

// tmux respawn-pane -k's update: the holder is terminated and the new copy claims at once, while
// the old one's lock may still be held.
static void a_claim_while_the_holder_is_terminated_takes_the_lock(void) {
    struct name name;
    name_new(&name, "terminated");
    struct child holder = start_holder(name.text);
    child_kill(&holder);
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    bool taken = one_copy_take_within(name.text, ONE_COPY_RETRY_MS, &lock, &why, &err) == status_ok;
    ONE_COPY_CHECK(taken);
    if (taken) {
        one_copy_drop(&lock);
    }
    child_end(&holder);
    name_end(&name);
}

static void a_second_copy_prints_its_line_and_exits(void) {
    struct name name;
    name_new(&name, "second-copy");
    struct one_copy_lock lock;
    ONE_COPY_CHECK(must_take(name.text, &lock));
    char err[1024], want[256];
    int code = run_child("claim-or-exit", name.text, "", err, sizeof err);
    snprintf(want, sizeof want, "%s is already open\n", name.text);
    ONE_COPY_CHECK(code == 1 && strcmp(err, want) == 0);
    one_copy_drop(&lock);
    code = run_child("claim-or-exit", name.text, "", err, sizeof err);
    ONE_COPY_CHECK(code == 0 && err[0] == '\0'); // the only copy
    name_end(&name);
}

static void a_lock_goes_with_its_process(void) {
    struct name name;
    name_new(&name, "exit");
    char err[1024];
    int code = run_child("hold-and-exit", name.text, "", err, sizeof err);
    ONE_COPY_CHECK(code == 0);
    struct one_copy_lock lock;
    ONE_COPY_CHECK(must_take(name.text, &lock));
    one_copy_drop(&lock);
    name_end(&name);
}

static void names_are_checked(void) {
    static const char *bad[] = {"", ".", "..", "a/b", "a\\b", "a b", "tuner:1"};
    char full[64];
    struct error err;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        ONE_COPY_CHECK(one_copy_lock_name(str_from(bad[i]), STR(""), full, sizeof full, &err) == status_failed);
    }
    ONE_COPY_CHECK(one_copy_lock_name(STR("tuner"), STR("a/b"), full, sizeof full, &err) == status_failed);
    ONE_COPY_CHECK(
        str_eq(error_text(&err), STR("ONE_COPY_SCOPE=\"a/b\" isn't usable: use letters, digits, '.', '_' and '-'")));
    ONE_COPY_CHECK(one_copy_lock_name(STR("a b"), STR(""), full, sizeof full, &err) == status_failed);
    ONE_COPY_CHECK(str_eq(error_text(&err), STR("\"a b\" isn't a usable name: use letters, digits, '.', '_' and '-'")));
    ONE_COPY_CHECK(one_copy_lock_name(STR("a\tb"), STR(""), full, sizeof full, &err) == status_failed);
    ONE_COPY_CHECK(str_eq(error_text(&err), STR("\"a\\tb\" isn't a usable name: use letters, digits, '.', '_' and '-'")));
    ONE_COPY_CHECK(one_copy_lock_name(STR("tuner"), STR(""), full, sizeof full, &err) == status_ok &&
                   strcmp(full, "tuner") == 0);
    ONE_COPY_CHECK(one_copy_lock_name(STR("tuner"), STR("t1"), full, sizeof full, &err) == status_ok &&
                   strcmp(full, "tuner-t1") == 0);
}

static void nothing_to_focus_when_nobody_holds_the_lock(void) {
    struct name name;
    name_new(&name, "focus");
    ONE_COPY_CHECK(!one_copy_os_focus(name.text));
    name_end(&name);
}

#ifdef _WIN32

// A second copy of a running app is told at once, not after the retry. The bound is generous:
// the answer takes milliseconds, the retry 5 seconds.
static void a_running_holder_is_answered_at_once(void) {
    struct name name;
    name_new(&name, "running");
    struct child holder = start_holder(name.text);
    uint64_t start = one_copy_os_now_ms();
    struct one_copy_lock lock;
    enum one_copy_why why;
    struct error err;
    bool taken = one_copy_take_within(name.text, ONE_COPY_RETRY_MS, &lock, &why, &err) == status_ok;
    uint64_t took = one_copy_os_now_ms() - start;
    ONE_COPY_CHECK(!taken && why == one_copy_already_open);
    ONE_COPY_CHECK(took < 1500);
    if (taken) {
        one_copy_drop(&lock);
    }
    child_end(&holder);
}

struct ending {
    struct one_copy_lock held;
};

static DWORD WINAPI end_after_300_ms(void *param) {
    struct ending *e = param;
    Sleep(300);
    one_copy_os_release(&e->held);
    return 0;
}

// A holder the claim can't see running is waited for, and its lock taken once it goes: one that
// hasn't recorded its id yet, one whose recorded process has ended, and one whose id now names
// some other program.
static void a_holder_not_seen_running_is_waited_for(void) {
    set_child("nothing", "x", "");
    struct child ended = child_start(nullptr, false, false, false);
    unset_child();
    uint32_t gone = ended.pid;
    (void)child_wait(&ended);
    child_end(&ended);
    struct child other = child_start("cmd.exe /c pause >nul", true, false, false);
    static const struct {
        const char *name;
        int pid; // 0 none, 1 the ended process, 2 the other program
    } cases[] = {{"no-id", 0}, {"ended", 1}, {"another-program", 2}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct name name;
        char test[64];
        snprintf(test, sizeof test, "not-running-%s", cases[i].name);
        name_new(&name, test);
        struct ending e;
        uint32_t pid = cases[i].pid == 1 ? gone : other.pid;
        one_copy_os_hold_as(name.text, cases[i].pid != 0, pid, &e.held);
        HANDLE thread = CreateThread(nullptr, 0, end_after_300_ms, &e, 0, nullptr);
        struct one_copy_lock lock;
        enum one_copy_why why;
        struct error err;
        bool taken = one_copy_take_within(name.text, ONE_COPY_RETRY_MS, &lock, &why, &err) == status_ok;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        if (!taken) {
            fprintf(stderr, "%s: %s\n", cases[i].name, err.text);
        }
        ONE_COPY_CHECK(taken);
        if (taken) {
            one_copy_drop(&lock);
        }
    }
    child_end(&other);
}

static void the_holder_records_its_process_id(void) {
    struct name name;
    name_new(&name, "pid");
    uint32_t pid = 0;
    ONE_COPY_CHECK(!one_copy_os_holder_pid(name.text, &pid));
    struct one_copy_lock lock;
    ONE_COPY_CHECK(must_take(name.text, &lock));
    ONE_COPY_CHECK(refused(name.text));
    ONE_COPY_CHECK(one_copy_os_holder_pid(name.text, &pid) && pid == one_copy_os_pid());
    one_copy_drop(&lock);
    ONE_COPY_CHECK(!one_copy_os_holder_pid(name.text, &pid));
}

#endif

int main(void) {
    const char *mode = getenv("ONE_COPY_TEST_CHILD");
    if (mode != nullptr && mode[0] != '\0') {
        return child_main(mode);
    }
    a_second_claim_is_refused_until_released();
    the_scope_gives_a_separate_lock();
    the_scope_comes_from_one_copy_scope();
    a_claim_while_the_holder_is_terminated_takes_the_lock();
    a_second_copy_prints_its_line_and_exits();
    a_lock_goes_with_its_process();
    names_are_checked();
    nothing_to_focus_when_nobody_holds_the_lock();
#ifdef _WIN32
    a_running_holder_is_answered_at_once();
    a_holder_not_seen_running_is_waited_for();
    the_holder_records_its_process_id();
#endif
    return check_end("one-copy");
}
