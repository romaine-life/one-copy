//! The lock on macOS and Linux: an `flock` on a file in the user's runtime or cache
//! folder.

use std::fs::{DirBuilder, File, OpenOptions};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
use std::path::PathBuf;

/// The held lock: an open file with an `flock` on it, let go when the file closes. Rust
/// opens it close-on-exec, so no program this one starts holds it.
pub struct Held {
    _file: File,
}

/// Flocks `one-copy/<full>.lock` in the lock folder: `None` when another process holds
/// it. An flock belongs to the open file, so a second claim in this same process is
/// refused too.
pub fn take(full: &str) -> std::io::Result<Option<Held>> {
    let path = lock_path(full)?;
    if let Some(dir) = path.parent() {
        DirBuilder::new().recursive(true).mode(0o700).create(dir)?;
    }
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o600)
        .open(&path)?;
    // SAFETY: the descriptor is open for the call.
    if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        let error = std::io::Error::last_os_error();
        return match error.raw_os_error() {
            Some(libc::EWOULDBLOCK) => Ok(None),
            _ => Err(error),
        };
    }
    Ok(Some(Held { _file: file }))
}

/// `<full>.lock` in `one-copy` in `$XDG_RUNTIME_DIR`, the user's own folder that ends
/// with the sign-in, else in the user's cache folder, as Go's `os.UserCacheDir` finds it.
pub fn lock_path(full: &str) -> std::io::Result<PathBuf> {
    let runtime = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .filter(|dir| dir.is_dir());
    let dir = match runtime {
        Some(dir) => dir,
        None => cache_dir()?,
    };
    Ok(dir.join("one-copy").join(format!("{full}.lock")))
}

fn cache_dir() -> std::io::Result<PathBuf> {
    let home = || {
        std::env::var_os("HOME")
            .filter(|home| !home.is_empty())
            .map(PathBuf::from)
            .ok_or_else(|| std::io::Error::other("neither $XDG_RUNTIME_DIR nor $HOME is set"))
    };
    if cfg!(target_os = "macos") {
        return Ok(home()?.join("Library").join("Caches"));
    }
    match std::env::var_os("XDG_CACHE_HOME").filter(|dir| !dir.is_empty()) {
        Some(dir) if PathBuf::from(&dir).is_absolute() => Ok(PathBuf::from(dir)),
        Some(_) => Err(std::io::Error::other(
            "$XDG_CACHE_HOME isn't an absolute path",
        )),
        None => Ok(home()?.join(".cache")),
    }
}

/// The flock records no holder to look up, so a claim that finds the lock held tries
/// again for the whole retry.
pub fn holder_running(_full: &str) -> bool {
    false
}

/// There is no window to find.
pub fn focus(_full: &str) -> bool {
    false
}
