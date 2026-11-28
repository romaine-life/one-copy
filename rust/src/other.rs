//! A platform no home app runs on: there is no lock to make, so every claim reports it
//! and the app starts anyway.

pub struct Held;

pub fn take(_full: &str) -> std::io::Result<Option<Held>> {
    Err(std::io::Error::other(format!(
        "one-copy has no lock on {}",
        std::env::consts::OS
    )))
}

pub fn holder_running(_full: &str) -> bool {
    false
}

pub fn focus(_full: &str) -> bool {
    false
}
