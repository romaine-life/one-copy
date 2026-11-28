use super::*;
use std::process::Command;

/// A name no running app and no other test uses. On macOS and Linux its lock files (the
/// name's, and each scope's given to [`Name::scoped`]) are removed when it's dropped.
struct Name {
    name: String,
    #[cfg_attr(not(unix), allow(dead_code))]
    full: std::cell::RefCell<Vec<String>>,
}

impl Name {
    fn new(test: &str) -> Name {
        let name = format!("test-{test}-{}", std::process::id());
        Name {
            full: std::cell::RefCell::new(vec![name.clone()]),
            name,
        }
    }

    fn scoped(&self, scope: &str) -> String {
        let full = lock_name(&self.name, Some(scope)).unwrap();
        self.full.borrow_mut().push(full.clone());
        full
    }
}

impl Drop for Name {
    fn drop(&mut self) {
        #[cfg(unix)]
        for full in self.full.borrow().iter() {
            let _ = std::fs::remove_file(unix::lock_path(full).unwrap());
        }
    }
}

fn must_take(full: &str) -> Lock {
    take_within(full, Duration::ZERO).unwrap_or_else(|error| panic!("claim {full}: {error}"))
}

fn refused(full: &str) {
    match take_within(full, Duration::ZERO) {
        Err(Error::AlreadyOpen) => {}
        other => panic!("claim {full} while held: got {other:?}, want AlreadyOpen"),
    }
}

/// The child process the tests below start: ONE_COPY_TEST_CHILD says what it does with
/// the name in ONE_COPY_TEST_NAME. Run as an ordinary test, it does nothing.
#[test]
fn child() {
    let Ok(mode) = std::env::var("ONE_COPY_TEST_CHILD") else {
        return;
    };
    let name = std::env::var("ONE_COPY_TEST_NAME").unwrap();
    match mode.as_str() {
        "claim-or-exit" => claim_or_exit_within(&name, Duration::ZERO),
        // Without a drop: the lock goes with the process.
        "hold-and-exit" => std::mem::forget(claim_within(&name, Duration::ZERO).unwrap()),
        _ => panic!("unknown child mode {mode}"),
    }
    std::process::exit(0);
}

/// Runs this test binary as [`child`], with `scope` as ONE_COPY_SCOPE, and returns its
/// exit code and stderr.
fn run_child(mode: &str, name: &str, scope: &str) -> (i32, String) {
    let output = Command::new(std::env::current_exe().unwrap())
        .args(["tests::child", "--exact", "--nocapture", "--test-threads=1"])
        .env("ONE_COPY_TEST_CHILD", mode)
        .env("ONE_COPY_TEST_NAME", name)
        .env(SCOPE_VARIABLE, scope)
        .output()
        .expect("start the child");
    (
        output.status.code().expect("the child was killed"),
        String::from_utf8_lossy(&output.stderr).into_owned(),
    )
}

#[test]
fn a_second_claim_is_refused_until_released() {
    let name = Name::new("second");
    let lock = must_take(&name.name);
    refused(&name.name);
    drop(lock);
    drop(must_take(&name.name));
}

#[test]
fn the_scope_gives_a_separate_lock() {
    let name = Name::new("scope");
    let _unscoped = must_take(&name.name);
    let throwaway = name.scoped("throwaway");
    let _scoped = must_take(&throwaway);
    refused(&throwaway);
    drop(must_take(&name.scoped("another")));
}

#[test]
fn the_scope_comes_from_one_copy_scope() {
    let name = Name::new("scope-variable");
    let _held = must_take(&name.name);
    name.scoped("throwaway");
    let (code, stderr) = run_child("claim-or-exit", &name.name, "throwaway");
    assert_eq!(
        (code, stderr.as_str()),
        (0, ""),
        "a scoped copy beside an unscoped one"
    );
}

#[test]
fn a_claim_while_the_holder_ends_takes_the_lock() {
    let name = Name::new("ending");
    let lock = must_take(&name.name);
    let ending = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(200));
        drop(lock);
    });
    let taken = take_within(&name.name, RETRY);
    ending.join().unwrap();
    assert!(taken.is_ok(), "claim while the holder ends: {taken:?}");
}

#[test]
fn a_second_copy_prints_its_line_and_exits() {
    let name = Name::new("second-copy");
    let lock = must_take(&name.name);
    let (code, stderr) = run_child("claim-or-exit", &name.name, "");
    assert_eq!(
        (code, stderr.as_str()),
        (1, format!("{} is already open\n", name.name).as_str())
    );
    drop(lock);
    let (code, stderr) = run_child("claim-or-exit", &name.name, "");
    assert_eq!((code, stderr.as_str()), (0, ""), "the only copy");
}

#[test]
fn a_lock_goes_with_its_process() {
    let name = Name::new("exit");
    let (code, stderr) = run_child("hold-and-exit", &name.name, "");
    assert_eq!(code, 0, "child holding the lock: {stderr}");
    drop(must_take(&name.name));
}

#[test]
fn names_are_checked() {
    for name in ["", ".", "..", "a/b", r"a\b", "a b", "tuner:1"] {
        assert!(
            matches!(lock_name(name, None), Err(Error::Name(_))),
            "name {name:?}"
        );
    }
    assert!(matches!(
        lock_name("tuner", Some("a/b")),
        Err(Error::Name(_))
    ));
    assert_eq!(lock_name("tuner", None).unwrap(), "tuner");
    assert_eq!(lock_name("tuner", Some("t1")).unwrap(), "tuner-t1");
}

#[cfg(windows)]
#[test]
fn the_holder_records_its_process_id() {
    let name = Name::new("pid");
    assert_eq!(windows::holder_pid(&name.name), None);
    let lock = must_take(&name.name);
    refused(&name.name);
    assert_eq!(windows::holder_pid(&name.name), Some(std::process::id()));
    drop(lock);
    assert_eq!(windows::holder_pid(&name.name), None);
}

#[test]
fn nothing_to_focus_when_nobody_holds_the_lock() {
    let name = Name::new("focus");
    assert!(!imp::focus(&name.name));
}
