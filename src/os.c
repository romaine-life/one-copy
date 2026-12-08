// house: os
// one-copy's calls into the OS, its one file that makes them (kb c-world-platforms, Nelson's
// exception of 2026-12-08: one-copy keeps its OS calls in one file of its own, as its Rust did).
//
// Windows: the named mutex Local\one-copy-<name> and, beside it, the holder's process id in the
// named shared memory Local\one-copy-<name>-pid (4 bytes, a native-endian uint32, the layout the
// Go and the Rust wrote), which a later copy reads to see whether the holder is still running and
// to find its window. macOS and Linux: an flock on one-copy/<name>.lock in the user's runtime or
// cache folder.
#include "one_copy_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


// "lock <full>: " and then the OS's words, into err.
static void os_fail(struct error *err, const char *full, const char *words) {
    error_set(err, "lock %s: %s", full, words);
}

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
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
// copy waits out the retry and finds no window to bring forward.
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

STATUS enum status one_copy_os_take(const char *full, struct one_copy_lock *lock, bool *taken, struct error *err) {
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
    lock->os[0] = (intptr_t)mutex;
    lock->os[1] = (intptr_t)os_record_pid(full, GetCurrentProcessId());
    *taken = true;
    return status_ok;
}

void one_copy_os_release(struct one_copy_lock *lock) {
    for (size_t i = 0; i < 2; i++) {
        if (lock->os[i] != 0) {
            CloseHandle((HANDLE)lock->os[i]);
            lock->os[i] = 0;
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

void one_copy_os_hold_as(const char *full, bool has_pid, uint32_t pid, struct one_copy_lock *lock) {
    size_t count;
    wchar_t *name = os_wide_name(full, "", &count);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    ALLOC_DROP(alloc_heap(), name, count);
    if (mutex == nullptr) {
        fprintf(stderr, "one-copy: make the mutex %s\n", full);
        abort();
    }
    lock->os[0] = (intptr_t)mutex;
    lock->os[1] = has_pid ? (intptr_t)os_record_pid(full, pid) : 0;
}

struct os_search {
    DWORD pid;
    HWND found;
};

// The first visible, unowned, activatable top-level window of the process searched for: an
// app's main window, not a dialog it owns, a tool window or a no-activate helper window.
static BOOL CALLBACK os_visit(HWND window, LPARAM param) {
    struct os_search *search = (struct os_search *)param;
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

bool one_copy_os_lock_path(const char *full, char *path, size_t size) {
    (void)full;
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

void one_copy_os_sleep_ms(uint32_t ms) {
    Sleep(ms);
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
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// The system's words for an errno, as the Rust's io::Error writes them.
static void os_errno_words(int code, char *out, size_t size) {
    snprintf(out, size, "%s (os error %d)", strerror(code), code);
}

static bool os_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// The user's cache folder, as Go's os.UserCacheDir finds it, into dir; false with the reason in
// why.
static bool os_cache_dir(char *dir, size_t size, const char **why) {
    const char *home = getenv("HOME");
    bool have_home = home != nullptr && home[0] != '\0';
#ifdef __APPLE__
    if (!have_home) {
        *why = "neither $XDG_RUNTIME_DIR nor $HOME is set";
        return false;
    }
    snprintf(dir, size, "%s/Library/Caches", home);
    return true;
#else
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg != nullptr && xdg[0] != '\0') {
        if (xdg[0] != '/') {
            *why = "$XDG_CACHE_HOME isn't an absolute path";
            return false;
        }
        snprintf(dir, size, "%s", xdg);
        return true;
    }
    if (!have_home) {
        *why = "neither $XDG_RUNTIME_DIR nor $HOME is set";
        return false;
    }
    snprintf(dir, size, "%s/.cache", home);
    return true;
#endif
}

// one-copy's folder, in $XDG_RUNTIME_DIR (the user's own folder that ends with the sign-in), else
// in the user's cache folder.
static bool os_lock_dir(char *dir, size_t size, const char **why) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime != nullptr && runtime[0] != '\0' && os_is_dir(runtime)) {
        snprintf(dir, size, "%s/one-copy", runtime);
        return true;
    }
    char cache[4096];
    if (!os_cache_dir(cache, sizeof cache, why)) {
        return false;
    }
    snprintf(dir, size, "%s/one-copy", cache);
    return true;
}

bool one_copy_os_lock_path(const char *full, char *path, size_t size) {
    char dir[4096];
    const char *why;
    if (!os_lock_dir(dir, sizeof dir, &why)) {
        return false;
    }
    snprintf(path, size, "%s/%s.lock", dir, full);
    return true;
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

STATUS enum status one_copy_os_take(const char *full, struct one_copy_lock *lock, bool *taken, struct error *err) {
    char dir[4096], path[4352], words[512];
    const char *why;
    if (!os_lock_dir(dir, sizeof dir, &why)) {
        os_fail(err, full, why);
        return status_failed;
    }
    snprintf(path, sizeof path, "%s/%s.lock", dir, full);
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
    lock->os[0] = fd;
    lock->os[1] = -1;
    *taken = true;
    return status_ok;
}

void one_copy_os_release(struct one_copy_lock *lock) {
    if (lock->os[0] >= 0) {
        close((int)lock->os[0]);
        lock->os[0] = -1;
    }
}

// The flock records no holder to look up, so a claim that finds the lock held tries again for
// the whole retry.
bool one_copy_os_holder_running(const char *full) {
    (void)full;
    return false;
}

bool one_copy_os_holder_pid(const char *full, uint32_t *pid) {
    (void)full;
    (void)pid;
    return false;
}

void one_copy_os_hold_as(const char *full, bool has_pid, uint32_t pid, struct one_copy_lock *lock) {
    (void)has_pid;
    (void)pid;
    bool taken = false;
    struct error err;
    if (one_copy_os_take(full, lock, &taken, &err) != status_ok || !taken) {
        fprintf(stderr, "one-copy: hold %s\n", full);
        abort();
    }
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

void one_copy_os_sleep_ms(uint32_t ms) {
    struct timespec t = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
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
