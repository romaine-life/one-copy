//! The lock on Windows: a named mutex, and beside it the holder's process id in named
//! shared memory, which a later copy reads to find the holder's window.

use std::ffi::OsStr;
use std::os::windows::ffi::OsStrExt;
use std::ptr::{null, null_mut};
use windows_sys::Win32::Foundation::{
    CloseHandle, ERROR_ALREADY_EXISTS, GetLastError, HANDLE, HWND, INVALID_HANDLE_VALUE, LPARAM,
};
use windows_sys::Win32::System::Memory::{
    CreateFileMappingW, FILE_MAP_READ, FILE_MAP_WRITE, MapViewOfFile, OpenFileMappingW,
    PAGE_READWRITE, UnmapViewOfFile,
};
use windows_sys::Win32::System::Threading::CreateMutexW;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GW_OWNER, GetWindow, GetWindowThreadProcessId, IsIconic, IsWindowVisible,
    SW_RESTORE, SetForegroundWindow, ShowWindow,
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
        _pid: record_pid(full),
    }))
}

/// Writes this process's id into the shared memory `Local\one-copy-<full>-pid`. One a
/// holder that just ended left open in a reader is written over, which is right: this
/// process holds the lock now. `None` when it can't be made: the lock still holds, and
/// a later copy just finds no window to bring forward.
fn record_pid(full: &str) -> Option<Handle> {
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
        view.Value.cast::<u32>().write_volatile(std::process::id());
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

/// The first visible, unowned top-level window of process `pid`: an app's main window,
/// not a tool window or dialog it owns.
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
            if owner == search.pid
                && IsWindowVisible(window) != 0
                && GetWindow(window, GW_OWNER).is_null()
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
