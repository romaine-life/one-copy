//! The lock on Windows: a named mutex, and beside it the holder's process id in named
//! shared memory, which a later copy reads to see whether the holder is still running and
//! to find its window.

use std::ffi::OsStr;
use std::os::windows::ffi::OsStrExt;
use std::ptr::{null, null_mut};
use windows_sys::Win32::Foundation::{
    CloseHandle, ERROR_ALREADY_EXISTS, GetLastError, HANDLE, HWND, INVALID_HANDLE_VALUE, LPARAM,
    STILL_ACTIVE, WAIT_TIMEOUT,
};
use windows_sys::Win32::System::Memory::{
    CreateFileMappingW, FILE_MAP_READ, FILE_MAP_WRITE, MapViewOfFile, OpenFileMappingW,
    PAGE_READWRITE, UnmapViewOfFile,
};
use windows_sys::Win32::System::Threading::{
    CreateMutexW, GetCurrentProcess, GetExitCodeProcess, OpenProcess, PROCESS_NAME_WIN32,
    PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, QueryFullProcessImageNameW,
    WaitForSingleObject,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GW_OWNER, GWL_EXSTYLE, GetWindow, GetWindowLongPtrW, GetWindowThreadProcessId,
    IsIconic, IsWindowVisible, SW_RESTORE, SetForegroundWindow, ShowWindow, WS_EX_NOACTIVATE,
    WS_EX_TOOLWINDOW,
};
use windows_sys::core::BOOL;

/// An owned handle, closed when dropped.
struct Handle(HANDLE);

// SAFETY: a kernel object's handle may be used and closed from any thread.
unsafe impl Send for Handle {}
// SAFETY: as above; nothing here uses the handle through a shared reference.
unsafe impl Sync for Handle {}

impl Drop for Handle {
    fn drop(&mut self) {
        // SAFETY: the handle is owned and open.
        unsafe { CloseHandle(self.0) };
    }
}

/// The held lock: a handle to the mutex, and to the shared memory holding this
/// process's id when it could be made. Windows destroys each with its last handle, so
/// the next claim after this process ends takes them. Neither handle is inheritable, so
/// no program this one starts holds them.
pub struct Held {
    _mutex: Handle,
    _pid: Option<Handle>,
}

fn wide(text: &str) -> Vec<u16> {
    OsStr::new(text).encode_wide().chain(Some(0)).collect()
}

fn pid_name(full: &str) -> Vec<u16> {
    wide(&format!(r"Local\one-copy-{full}-pid"))
}

/// Makes the mutex `Local\one-copy-<full>`, in this sign-in session's namespace:
/// `None` when it already existed, held by another copy. A copy that finds it held
/// closes its own handle at once, so the mutex goes when its holder does.
pub fn take(full: &str) -> std::io::Result<Option<Held>> {
    let name = wide(&format!(r"Local\one-copy-{full}"));
    // SAFETY: name is NUL-terminated; no security attributes; not owned.
    let mutex = unsafe { CreateMutexW(null(), 0, name.as_ptr()) };
    // SAFETY: reads the calling thread's last error, set by CreateMutexW.
    let error = unsafe { GetLastError() };
    if mutex.is_null() {
        return Err(std::io::Error::from_raw_os_error(error as i32));
    }
    let mutex = Handle(mutex);
    if error == ERROR_ALREADY_EXISTS {
        return Ok(None);
    }
    Ok(Some(Held {
        _mutex: mutex,
        _pid: record_pid(full, std::process::id()),
    }))
}

/// Writes `pid` (this process's id, but for a test) into the shared memory
/// `Local\one-copy-<full>-pid`: 4 bytes, the id as a native-endian `u32`, the layout the
/// Go package writes too. One a holder that just ended left open in a reader is written
/// over, which is right: this process holds the lock now. `None` when it can't be made:
/// the lock still holds, and a later copy waits out the retry and finds no window to
/// bring forward.
fn record_pid(full: &str, pid: u32) -> Option<Handle> {
    let name = pid_name(full);
    // SAFETY: name is NUL-terminated; backed by the paging file, 4 bytes.
    let section = unsafe {
        CreateFileMappingW(
            INVALID_HANDLE_VALUE,
            null(),
            PAGE_READWRITE,
            0,
            4,
            name.as_ptr(),
        )
    };
    if section.is_null() {
        return None;
    }
    let section = Handle(section);
    // SAFETY: the section is open and 4 bytes long.
    let view = unsafe { MapViewOfFile(section.0, FILE_MAP_WRITE, 0, 0, 4) };
    if view.Value.is_null() {
        return None;
    }
    // SAFETY: the view is 4 writable, page-aligned bytes, unmapped once written.
    unsafe {
        view.Value.cast::<u32>().write_volatile(pid);
        UnmapViewOfFile(view);
    }
    Some(section)
}

/// The process id the lock's holder recorded, when one holds it.
pub fn holder_pid(full: &str) -> Option<u32> {
    let name = pid_name(full);
    // SAFETY: name is NUL-terminated; not inherited.
    let section = unsafe { OpenFileMappingW(FILE_MAP_READ, 0, name.as_ptr()) };
    if section.is_null() {
        return None;
    }
    let section = Handle(section);
    // SAFETY: the section is open and 4 bytes long.
    let view = unsafe { MapViewOfFile(section.0, FILE_MAP_READ, 0, 0, 4) };
    if view.Value.is_null() {
        return None;
    }
    // SAFETY: the view is 4 readable, page-aligned bytes, unmapped once read.
    let pid = unsafe {
        let pid = view.Value.cast::<u32>().read_volatile();
        UnmapViewOfFile(view);
        pid
    };
    (pid != 0).then_some(pid)
}

/// Whether the lock's holder is a copy that is running: its recorded process is running
/// and is this same program. `false` when there's no id recorded yet, the process can't
/// be opened, it has ended or is ending (terminated, it stays unsignaled for a while with
/// the lock still held, but its exit code is set at once), or the id now belongs to some
/// other program: a holder that died and whose id was given to a new process.
pub fn holder_running(full: &str) -> bool {
    holder_pid(full).is_some_and(running)
}

fn running(pid: u32) -> bool {
    // SAFETY: opens a handle to process pid, closed when dropped; none when it's gone.
    let process = unsafe {
        OpenProcess(
            PROCESS_SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
            0,
            pid,
        )
    };
    if process.is_null() {
        return false;
    }
    let process = Handle(process);
    let mut code = 0u32;
    // SAFETY: the handle is open with SYNCHRONIZE and PROCESS_QUERY_LIMITED_INFORMATION.
    let live = unsafe {
        WaitForSingleObject(process.0, 0) == WAIT_TIMEOUT
            && GetExitCodeProcess(process.0, &mut code) != 0
            && code == STILL_ACTIVE as u32
    };
    // SAFETY: GetCurrentProcess is a pseudo-handle, never closed.
    let ours = image_name(unsafe { GetCurrentProcess() });
    live && ours.is_some() && image_name(process.0) == ours
}

/// The file name of `process`'s program, lowercased (`tuner.exe`), without its folder:
/// two releases of one app run from different version folders.
fn image_name(process: HANDLE) -> Option<String> {
    let mut path = vec![0u16; 32_768];
    let mut len = path.len() as u32;
    // SAFETY: path holds len u16s; the call writes at most that many and sets len.
    let ok = unsafe {
        QueryFullProcessImageNameW(process, PROCESS_NAME_WIN32, path.as_mut_ptr(), &mut len)
    };
    if ok == 0 {
        return None;
    }
    let path = String::from_utf16_lossy(&path[..len as usize]);
    let name = path.rsplit(['\\', '/']).next().unwrap_or(&path);
    Some(name.to_lowercase())
}

/// A test's holder: the mutex, with `pid` recorded beside it when given, as a holder
/// that is starting (no id yet) or that died with its id since given to another process.
#[cfg(test)]
pub fn hold_as(full: &str, pid: Option<u32>) -> Held {
    let name = wide(&format!(r"Local\one-copy-{full}"));
    // SAFETY: as in take.
    let mutex = unsafe { CreateMutexW(null(), 0, name.as_ptr()) };
    assert!(!mutex.is_null(), "make the mutex {full}");
    Held {
        _mutex: Handle(mutex),
        _pid: pid.and_then(|pid| record_pid(full, pid)),
    }
}

/// Brings the holder's window forward, restoring it if minimized.
pub fn focus(full: &str) -> bool {
    let Some(window) = holder_pid(full).and_then(window_of) else {
        return false;
    };
    // SAFETY: window is a window handle EnumWindows just gave; a window closed since
    // makes these calls fail, nothing worse.
    unsafe {
        if IsIconic(window) != 0 {
            ShowWindow(window, SW_RESTORE);
        }
        SetForegroundWindow(window) != 0
    }
}

/// The first visible, unowned, activatable top-level window of process `pid`: an app's
/// main window, not a dialog it owns, a tool window or a no-activate helper window.
fn window_of(pid: u32) -> Option<HWND> {
    struct Search {
        pid: u32,
        found: HWND,
    }

    unsafe extern "system" fn visit(window: HWND, search: LPARAM) -> BOOL {
        // SAFETY: search is the &mut Search passed to EnumWindows below, which is
        // still running; window is a top-level window it gave.
        unsafe {
            let search = &mut *(search as *mut Search);
            let mut owner = 0u32;
            GetWindowThreadProcessId(window, &mut owner);
            // A tool or no-activate window is never the app's main window: winit, under
            // Bevy, keeps a visible 12x12 `Winit Thread Event Target` popup with both,
            // which comes first in the z-order once the main window is minimized (FP-17,
            // String Lab on treadmill).
            let ex_style = GetWindowLongPtrW(window, GWL_EXSTYLE) as u32;
            if owner == search.pid
                && IsWindowVisible(window) != 0
                && GetWindow(window, GW_OWNER).is_null()
                && ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) == 0
            {
                search.found = window;
                return 0;
            }
        }
        1
    }

    let mut search = Search {
        pid,
        found: null_mut(),
    };
    // SAFETY: visit reads the Search through lparam only while EnumWindows runs.
    unsafe { EnumWindows(Some(visit), &mut search as *mut Search as LPARAM) };
    (!search.found.is_null()).then_some(search.found)
}
