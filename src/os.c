// house: os
// one-copy's calls into the OS, its one file that makes them (kb c-world-platforms, Nelson's
// exception of 2026-12-08: one-copy keeps its OS calls in one file of its own, as its Rust did).
//
// Windows: the named mutex Local\one-copy-<name> and, beside it, the holder's process id in the
// named shared memory Local\one-copy-<name>-pid (4 bytes, a native-endian uint32, the layout the
// Go and the Rust wrote), which a later copy reads to see whether the holder is still running and
// to find its window. macOS and Linux: an flock on <name>.lock in the folder the caller names.
#include "one_copy_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


// "lock <full>: " and then the OS's words, into err.
static void os_fail(struct error *err, const char *full, const char *words) {
    error_set(err, "lock %s: %s", full, words);
}

#ifdef _WIN32

#include <wchar.h>
#include <wctype.h>
#include <windows.h>

// L"Local\\one-copy-<full><suffix>": full is a checked name (ASCII letters, digits, '.', '_'
// and '-'), so it widens byte for byte. Grabbed from the heap; *count is what to drop.
static wchar_t *os_wide_name(const char *full, const char *suffix, size_t *count) {
    static const char prefix[] = "Local\\one-copy-";
    size_t p = sizeof prefix - 1, f = strlen(full), s = strlen(suffix);
    *count = p + f + s + 1;
    wchar_t *w = ALLOC(alloc_heap(), wchar_t, *count);
    size_t n = 0;
    for (size_t i = 0; i < p; i++) {
        w[n++] = (wchar_t)prefix[i];
    }
    for (size_t i = 0; i < f; i++) {
        w[n++] = (wchar_t)(unsigned char)full[i];
    }
    for (size_t i = 0; i < s; i++) {
        w[n++] = (wchar_t)suffix[i];
    }
    w[n] = L'\0';
    return w;
}

// The system's words for code, as the Rust's io::Error writes them: the message without its line
// break, then " (os error <code>)".
static void os_words(DWORD code, char *out, size_t size) {
    wchar_t message[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, message,
                             sizeof message / sizeof message[0], nullptr);
    while (n > 0 && (message[n - 1] == L'\r' || message[n - 1] == L'\n' || message[n - 1] == L' ')) {
        n--;
    }
    char text[1024];
    int len = n == 0 ? 0 : WideCharToMultiByte(CP_UTF8, 0, message, (int)n, text, (int)sizeof text - 1, nullptr, nullptr);
    if (len <= 0) {
        snprintf(out, size, "Unknown error (os error %lu)", (unsigned long)code);
        return;
    }
    text[len] = '\0';
    snprintf(out, size, "%s (os error %lu)", text, (unsigned long)code);
}

// Writes pid into the shared memory beside the mutex: 4 bytes, the id as a native-endian uint32.
// One a holder that just ended left open in a reader is written over, which is right: this
// process holds the lock now. nullptr when it can't be made: the lock still holds, and a later
// copy, finding no id to check or wait on, is answered at once and finds no window to bring forward.
static HANDLE os_record_pid(const char *full, uint32_t pid) {
    size_t count;
    wchar_t *name = os_wide_name(full, "-pid", &count);
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4, name);
    ALLOC_DROP(alloc_heap(), name, count);
    if (section == nullptr) {
        return nullptr;
    }
    void *view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 4);
    if (view == nullptr) {
        CloseHandle(section);
        return nullptr;
    }
    *(volatile uint32_t *)view = pid;
    UnmapViewOfFile(view);
    return section;
}

STATUS enum status one_copy_os_take(const char *full, str folder, struct one_copy_lock *lock, bool *taken,
                                    struct error *err) {
    (void)folder;
    size_t count;
    wchar_t *name = os_wide_name(full, "", &count);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    DWORD error = GetLastError();
    ALLOC_DROP(alloc_heap(), name, count);
    if (mutex == nullptr) {
        char words[768];
        os_words(error, words, sizeof words);
        os_fail(err, full, words);
        return status_failed;
    }
    if (error == ERROR_ALREADY_EXISTS) {
        // Held by another copy: this handle closes at once, so the mutex goes when its holder does.
        CloseHandle(mutex);
        *taken = false;
        return status_ok;
    }
    lock->handles[0] = mutex;
    lock->handles[1] = os_record_pid(full, GetCurrentProcessId());
    *taken = true;
    return status_ok;
}

STATUS enum status one_copy_os_take_handed(const char *full, uint32_t from, int fd, struct one_copy_lock *lock,
                                           bool *taken, struct error *err) {
    (void)fd;
    size_t count;
    wchar_t *name = os_wide_name(full, "", &count);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    DWORD error = GetLastError();
    ALLOC_DROP(alloc_heap(), name, count);
    if (mutex == nullptr) {
        char words[768];
        os_words(error, words, sizeof words);
        os_fail(err, full, words);
        return status_failed;
    }
    // Held still by the world that handed it (its record names that world), or made here because
    // that world has let it go since. Held by anyone else, it isn't this process's to keep.
    uint32_t pid = 0;
    if (error == ERROR_ALREADY_EXISTS && (!one_copy_os_holder_pid(full, &pid) || pid != from)) {
        CloseHandle(mutex);
        *taken = false;
        return status_ok;
    }
    lock->handles[0] = mutex;
    lock->handles[1] = os_record_pid(full, GetCurrentProcessId());
    *taken = true;
    return status_ok;
}

void one_copy_os_record_self(const struct one_copy_lock *lock) {
    if (lock->handles[1] == nullptr) {
        return;
    }
    void *view = MapViewOfFile(lock->handles[1], FILE_MAP_WRITE, 0, 0, 4);
    if (view != nullptr) {
        *(volatile uint32_t *)view = GetCurrentProcessId();
        UnmapViewOfFile(view);
    }
}

void one_copy_os_close_fd(int fd) {
    (void)fd;
}

static SRWLOCK os_list_mu = SRWLOCK_INIT;

void one_copy_os_list_lock(void) {
    AcquireSRWLockExclusive(&os_list_mu);
}

void one_copy_os_list_unlock(void) {
    ReleaseSRWLockExclusive(&os_list_mu);
}

int one_copy_os_inherit(const struct one_copy_lock *lock) {
    (void)lock;
    return -1;
}

void one_copy_os_release(struct one_copy_lock *lock) {
    for (size_t i = 0; i < 2; i++) {
        if (lock->handles[i] != nullptr) {
            CloseHandle(lock->handles[i]);
            lock->handles[i] = nullptr;
        }
    }
}

bool one_copy_os_holder_pid(const char *full, uint32_t *pid) {
    size_t count;
    wchar_t *name = os_wide_name(full, "-pid", &count);
    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    ALLOC_DROP(alloc_heap(), name, count);
    if (section == nullptr) {
        return false;
    }
    void *view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 4);
    if (view == nullptr) {
        CloseHandle(section);
        return false;
    }
    uint32_t got = *(volatile const uint32_t *)view;
    UnmapViewOfFile(view);
    CloseHandle(section);
    *pid = got;
    return got != 0;
}

// The file name of process's program, lowercased (tuner.exe), without its folder: two releases
// of one app run from different version folders. Into name (count wide characters); false when
// it can't be read.
static bool os_image_name(HANDLE process, wchar_t *name, size_t count) {
    enum : DWORD { size = 32768 }; // Go's windows.MAX_LONG_PATH
    wchar_t *path = ALLOC(alloc_heap(), wchar_t, size);
    DWORD len = size;
    bool ok = QueryFullProcessImageNameW(process, 0, path, &len) != 0;
    if (ok) {
        size_t start = 0;
        for (size_t i = 0; i < len; i++) {
            if (path[i] == L'\\' || path[i] == L'/') {
                start = i + 1;
            }
        }
        size_t n = 0;
        for (size_t i = start; i < len && n + 1 < count; i++) {
            name[n++] = (wchar_t)towlower(path[i]);
        }
        name[n] = L'\0';
    }
    ALLOC_DROP(alloc_heap(), path, size);
    return ok;
}

// Whether pid is running and is this same program. A terminated process stays unsignaled for a
// while with the lock still held, but its exit code is set at once, so the exit code is what
// tells it from a running one.
static bool os_running(uint32_t pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return false;
    }
    DWORD code = 0;
    bool live = WaitForSingleObject(process, 0) == WAIT_TIMEOUT && GetExitCodeProcess(process, &code) != 0 &&
                code == STILL_ACTIVE;
    wchar_t ours[512], theirs[512];
    bool same = live && os_image_name(GetCurrentProcess(), ours, 512) && os_image_name(process, theirs, 512) &&
                wcscmp(ours, theirs) == 0;
    CloseHandle(process);
    return same;
}

bool one_copy_os_holder_running(const char *full) {
    uint32_t pid;
    return one_copy_os_holder_pid(full, &pid) && os_running(pid);
}

// The holder isn't seen running: one that is ending (tmux respawn-pane -k terminates it and starts
// the new copy at once) keeps its mutex until its process has ended, which its process handle
// signals. A holder with no id yet, or one whose process can't be opened, has nothing to wait on.
STATUS enum status one_copy_os_wait(const char *full, str folder, uint32_t ms, struct one_copy_lock *lock, bool *taken,
                                    struct error *err) {
    uint32_t pid;
    if (!one_copy_os_holder_pid(full, &pid)) {
        *taken = false;
        return status_ok;
    }
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (process != nullptr) {
        (void)WaitForSingleObject(process, ms);
        CloseHandle(process);
    }
    return one_copy_os_take(full, folder, lock, taken, err);
}

void one_copy_os_hold_as(const char *full, bool has_pid, uint32_t pid, struct one_copy_lock *lock) {
    size_t count;
    wchar_t *name = os_wide_name(full, "", &count);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    ALLOC_DROP(alloc_heap(), name, count);
    if (mutex == nullptr) {
        fault("one-copy: make the mutex %s", full);
    }
    lock->handles[0] = mutex;
    lock->handles[1] = has_pid ? os_record_pid(full, pid) : nullptr;
}

struct os_search {
    DWORD pid;
    HWND found;
};

// The first visible, unowned, activatable top-level window of the process searched for: an
// app's main window, not a dialog it owns, a tool window or a no-activate helper window.
static BOOL CALLBACK os_visit(HWND window, LPARAM param) {
    // EnumWindows hands back the LPARAM one_copy_os_focus gave it, the search's address.
    struct os_search *search = (struct os_search *)param; // NOLINT(performance-no-int-to-ptr)
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    // A tool or no-activate window is never the app's main window: winit, under Bevy, keeps a
    // visible 12x12 "Winit Thread Event Target" popup with both, which comes first in the
    // z-order once the main window is minimized (FP-17, String Lab on treadmill).
    LONG_PTR ex_style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (owner == search->pid && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr &&
        (ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) == 0) {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

bool one_copy_os_focus(const char *full) {
    uint32_t pid;
    if (!one_copy_os_holder_pid(full, &pid)) {
        return false;
    }
    struct os_search search = {.pid = pid, .found = nullptr};
    EnumWindows(os_visit, (LPARAM)&search);
    if (search.found == nullptr) {
        return false;
    }
    if (IsIconic(search.found)) {
        ShowWindow(search.found, SW_RESTORE);
    }
    return SetForegroundWindow(search.found) != 0;
}

bool one_copy_os_lock_path(const char *full, str folder, char *path, size_t size) {
    (void)full;
    (void)folder;
    (void)path;
    (void)size;
    return false;
}

uint32_t one_copy_os_pid(void) {
    return GetCurrentProcessId();
}

uint64_t one_copy_os_now_ms(void) {
    return GetTickCount64();
}

void one_copy_os_stderr(const char *bytes, size_t len) {
    HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    size_t done = 0;
    while (done < len && out != nullptr && out != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        size_t left = len - done;
        if (!WriteFile(out, &bytes[done], left > 0x10000 ? 0x10000 : (DWORD)left, &wrote, nullptr) || wrote == 0) {
            return;
        }
        done += wrote;
    }
}

#else // macOS and Linux

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// The system's words for an errno, as the Rust's io::Error writes them.
static void os_errno_words(int code, char *out, size_t size) {
    snprintf(out, size, "%s (os error %d)", strerror(code), code);
}

// folder/full.lock into path; false when it doesn't fit.
static bool os_lock_file(const char *full, str folder, char *path, size_t size) {
    int n = snprintf(path, size, "%.*s/%s.lock", (int)folder.len, folder.ptr, full);
    return n > 0 && (size_t)n < size;
}

bool one_copy_os_lock_path(const char *full, str folder, char *path, size_t size) {
    return folder.len > 0 && os_lock_file(full, folder, path, size);
}

// mkdir -p, each folder made 0700; false with errno set.
static bool os_make_dirs(char *path) {
    for (size_t i = 1; path[i] != '\0'; i++) {
        if (path[i] == '/') {
            path[i] = '\0';
            if (mkdir(path, 0700) != 0 && errno != EEXIST) {
                path[i] = '/';
                return false;
            }
            path[i] = '/';
        }
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

STATUS enum status one_copy_os_take(const char *full, str folder, struct one_copy_lock *lock, bool *taken,
                                    struct error *err) {
    char dir[4096], path[4352], words[512];
    if (folder.len == 0) {
        os_fail(err, full, "no folder for lock files was given");
        return status_failed;
    }
    if (folder.len >= sizeof dir || !os_lock_file(full, folder, path, sizeof path)) {
        os_fail(err, full, "the lock file's path (the folder, the name and the scope) is too long");
        return status_failed;
    }
    memcpy(dir, folder.ptr, folder.len);
    dir[folder.len] = '\0';
    if (!os_make_dirs(dir)) {
        os_errno_words(errno, words, sizeof words);
        os_fail(err, full, words);
        return status_failed;
    }
    // Close-on-exec, so no program this one starts holds it. An flock belongs to the open file,
    // so a second claim in this same process is refused too.
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        os_errno_words(errno, words, sizeof words);
        os_fail(err, full, words);
        return status_failed;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int code = errno;
        close(fd);
        if (code == EWOULDBLOCK) {
            *taken = false;
            return status_ok;
        }
        os_errno_words(code, words, sizeof words);
        os_fail(err, full, words);
        return status_failed;
    }
    lock->fd = fd;
    *taken = true;
    return status_ok;
}

STATUS enum status one_copy_os_take_handed(const char *full, uint32_t from, int fd, struct one_copy_lock *lock,
                                           bool *taken, struct error *err) {
    (void)full;
    (void)from;
    (void)err;
    *taken = false;
    if (fd < 0) {
        return status_ok; // none was kept: the claim takes the lock as any other
    }
    // The inherited descriptor shares the old world's open file, and so its flock: taking it again
    // on that file succeeds, and on any other it doesn't.
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return status_ok;
    }
    lock->fd = fd;
    *taken = true;
    return status_ok;
}

void one_copy_os_record_self(const struct one_copy_lock *lock) {
    (void)lock; // the flock records no holder
}

void one_copy_os_close_fd(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

static pthread_mutex_t os_list_mu = PTHREAD_MUTEX_INITIALIZER;

void one_copy_os_list_lock(void) {
    (void)pthread_mutex_lock(&os_list_mu);
}

void one_copy_os_list_unlock(void) {
    (void)pthread_mutex_unlock(&os_list_mu);
}

int one_copy_os_inherit(const struct one_copy_lock *lock) {
    return lock->fd < 0 ? -1 : fcntl(lock->fd, F_DUPFD_CLOEXEC, 0);
}

void one_copy_os_release(struct one_copy_lock *lock) {
    if (lock->fd >= 0) {
        close(lock->fd);
        lock->fd = -1;
    }
}

// The flock records no holder to look up.
bool one_copy_os_holder_running(const char *full) {
    (void)full;
    return false;
}

// Nothing to wait on: an flock has no timed wait, and a blocking one on a helper thread would be
// left stuck when its claim gives up (the hub's call, 2026-12-08). A claim answers at once.
STATUS enum status one_copy_os_wait(const char *full, str folder, uint32_t ms, struct one_copy_lock *lock, bool *taken,
                                    struct error *err) {
    (void)full;
    (void)folder;
    (void)ms;
    (void)lock;
    (void)err;
    *taken = false;
    return status_ok;
}

bool one_copy_os_holder_pid(const char *full, uint32_t *pid) {
    (void)full;
    (void)pid;
    return false;
}

// There is no window to find.
bool one_copy_os_focus(const char *full) {
    (void)full;
    return false;
}

uint32_t one_copy_os_pid(void) {
    return (uint32_t)getpid();
}

uint64_t one_copy_os_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

void one_copy_os_stderr(const char *bytes, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t wrote = write(2, &bytes[done], len - done);
        if (wrote <= 0) {
            if (wrote < 0 && errno == EINTR) {
                continue;
            }
            return;
        }
        done += (size_t)wrote;
    }
}

#endif
