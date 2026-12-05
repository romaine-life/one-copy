//! Keeps each interactive home app to one copy (FP-17, AHT-218), as the Go package
//! `forgejo.romaine.life/ordos/one-copy` does.
//!
//! An app calls [`claim_or_exit`] (a terminal app) or [`claim_or_focus`] (a desktop app)
//! at the start of its interactive run, never at the top of `main`: its subcommands, a
//! `--list`, a `version` or an engine it starts must still run while it is open. The
//! first copy holds a per-user named lock until it ends; a later copy prints
//! `<name> is already open` and exits 1, or brings the running copy's window forward and
//! exits 0. The at menu brings the one copy's window to him.
//!
//! The lock is a named mutex, `Local\one-copy-<name>`, on Windows, and an `flock` on
//! `one-copy/<name>.lock` in `$XDG_RUNTIME_DIR` or the user's cache folder on macOS and
//! Linux. Neither is inherited by a program the app starts, and the OS lets either go
//! when the process ends, crash included.
//!
//! A claim that finds the lock held answers at once when the holder is running. On
//! Windows it reads the holder's recorded process id and sees that process running and
//! the same program; only when it can't (no id yet, a holder ending, an id given to some
//! other program since) does it try again, for up to 5 seconds. looper and tuner update
//! themselves with `tmux respawn-pane -k`, which terminates the old copy and starts the
//! new one in the same step (at-tmux `win32/win32-pty.c:416-418`), so the new copy starts
//! while the old one's lock is still going. On macOS and Linux the `flock` records no
//! holder, so a claim there always tries again for the 5 seconds.
//!
//! `ONE_COPY_SCOPE`, when set, is appended to the name, so a copy started on a throwaway
//! tmux server for a test runs beside his.

use std::fmt;
use std::time::{Duration, Instant};

#[cfg(not(any(windows, unix)))]
mod other;
#[cfg(unix)]
mod unix;
#[cfg(windows)]
mod windows;

#[cfg(not(any(windows, unix)))]
use other as imp;
#[cfg(unix)]
use unix as imp;
#[cfg(windows)]
use windows as imp;

#[cfg(test)]
mod tests;

/// The environment variable whose value, when set, is appended to every lock name.
pub const SCOPE_VARIABLE: &str = "ONE_COPY_SCOPE";

/// How long a claim keeps trying a lock whose holder isn't seen running, and how often.
const RETRY: Duration = Duration::from_secs(5);
const POLL: Duration = Duration::from_millis(50);

/// A held claim, let go when dropped or when the process ends.
#[must_use = "the lock is let go when this is dropped"]
pub struct Lock(#[allow(dead_code)] imp::Held);

impl fmt::Debug for Lock {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("Lock")
    }
}

/// Why a claim didn't take the lock.
#[derive(Debug)]
pub enum Error {
    /// Another copy holds it.
    AlreadyOpen,
    /// The name, or `ONE_COPY_SCOPE`, can't name a lock; the text says which.
    Name(String),
    /// The OS couldn't make the lock.
    Os {
        /// The lock's full name.
        lock: String,
        /// What the OS said.
        error: std::io::Error,
    },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::AlreadyOpen => f.write_str("already open"),
            Error::Name(text) => f.write_str(text),
            Error::Os { lock, error } => write!(f, "lock {lock}: {error}"),
        }
    }
}

impl std::error::Error for Error {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Error::Os { error, .. } => Some(error),
            _ => None,
        }
    }
}

/// Takes the per-user lock called `name` for this process. [`Error::AlreadyOpen`] when
/// another copy holds it: at once when that copy is seen running, else when it still
/// holds it after 5 seconds.
pub fn claim(name: &str) -> Result<Lock, Error> {
    claim_within(name, RETRY)
}

/// Holds the lock called `name` for the rest of the process's life, or, when another
/// copy holds it, prints `<name> is already open` to stderr and exits 1. A lock that
/// can't be checked at all is reported on stderr and the app starts anyway: a lock that
/// fails never keeps him out of his app.
pub fn claim_or_exit(name: &str) {
    claim_or_exit_within(name, RETRY);
}

/// A desktop app's claim: holds the lock called `name` for the rest of the process's
/// life, or, when another copy holds it, brings that copy's window forward
/// ([`focus_running`]) and exits 0. `Err` is a lock that couldn't be checked, which the
/// app logs and runs on; it is never [`Error::AlreadyOpen`].
pub fn claim_or_focus(name: &str) -> Result<(), Error> {
    match claim(name) {
        Ok(lock) => {
            std::mem::forget(lock);
            Ok(())
        }
        Err(Error::AlreadyOpen) => {
            focus_running(name);
            std::process::exit(0);
        }
        Err(error) => Err(error),
    }
}

/// Brings the window of the copy holding `name` forward: its visible top-level window,
/// restored if minimized. `false` when it found none: nobody holds the lock, the holder
/// has no window yet, or (macOS, Linux) there is no window to find. Windows gives the
/// foreground only to a process allowed to take it, such as one he just started; when
/// it refuses, the window flashes in the taskbar instead.
pub fn focus_running(name: &str) -> bool {
    match lock_name(name, scope().as_deref()) {
        Ok(full) => imp::focus(&full),
        Err(_) => false,
    }
}

fn claim_or_exit_within(name: &str, wait: Duration) {
    match claim_within(name, wait) {
        Ok(lock) => std::mem::forget(lock),
        Err(Error::AlreadyOpen) => {
            eprintln!("{name} is already open");
            std::process::exit(1);
        }
        Err(error) => {
            eprintln!("{name}: couldn't check for another open copy ({error}); starting anyway")
        }
    }
}

fn claim_within(name: &str, wait: Duration) -> Result<Lock, Error> {
    take_within(&lock_name(name, scope().as_deref())?, wait)
}

fn take_within(full: &str, wait: Duration) -> Result<Lock, Error> {
    let deadline = Instant::now() + wait;
    loop {
        match imp::take(full) {
            Ok(Some(held)) => return Ok(Lock(held)),
            Ok(None) => {}
            Err(error) => {
                return Err(Error::Os {
                    lock: full.to_string(),
                    error,
                });
            }
        }
        if imp::holder_running(full) || Instant::now() >= deadline {
            return Err(Error::AlreadyOpen);
        }
        std::thread::sleep(POLL);
    }
}

fn scope() -> Option<String> {
    std::env::var(SCOPE_VARIABLE)
        .ok()
        .filter(|scope| !scope.is_empty())
}

/// `name` with the scope appended, checked to be usable in a mutex name and a file name.
fn lock_name(name: &str, scope: Option<&str>) -> Result<String, Error> {
    if !valid(name) {
        return Err(Error::Name(format!(
            "{name:?} isn't a usable name: use letters, digits, '.', '_' and '-'"
        )));
    }
    match scope {
        None => Ok(name.to_string()),
        Some(scope) if valid(scope) => Ok(format!("{name}-{scope}")),
        Some(scope) => Err(Error::Name(format!(
            "{SCOPE_VARIABLE}={scope:?} isn't usable: use letters, digits, '.', '_' and '-'"
        ))),
    }
}

fn valid(text: &str) -> bool {
    !text.is_empty()
        && text != "."
        && text != ".."
        && text
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-'))
}
