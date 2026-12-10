use super::{run, Args};
use std::ffi::c_void;
use std::{
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
    time::Duration,
};
#[link(name = "kernel32")]
extern "system" {
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> *mut c_void;
    fn WaitForSingleObject(handle: *mut c_void, ms: u32) -> u32;
    fn CloseHandle(handle: *mut c_void) -> i32;
}
struct Parent(*mut c_void);
impl Drop for Parent {
    fn drop(&mut self) {
        unsafe {
            CloseHandle(self.0);
        }
    }
}
fn acknowledge(directory: &Path, id: &str, code: i32) {
    let temporary = directory.join(format!("{id}.done.tmp"));
    if std::fs::write(&temporary, code.to_string()).is_ok() {
        let _ = std::fs::rename(temporary, directory.join(format!("{id}.done")));
    }
}
pub fn serve(directory: PathBuf, parent: u32) -> Result<(), String> {
    let parent = Parent(unsafe { OpenProcess(0x100000, 0, parent) });
    if parent.0.is_null() {
        return Err("scene service parent unavailable".into());
    }
    let active = Arc::new(AtomicUsize::new(0));

    loop {
        if unsafe { WaitForSingleObject(parent.0, 0) } == 0 {
            return Ok(());
        }
        let mut requests = Vec::new();
        for entry in std::fs::read_dir(&directory)
            .map_err(|e| e.to_string())?
            .flatten()
        {
            let path = entry.path();
            if path.extension().and_then(|s| s.to_str()) == Some("req") {
                requests.push(path);
            }
        }
        // Foreground requests are submitted before speculative requests.
        requests.sort_by_key(|p| p.file_name().unwrap().to_os_string());
        for path in requests {
            if active.load(Ordering::Acquire) >= 8 {
                break;
            }
            let Some(id) = path.file_stem().and_then(|s| s.to_str()).map(str::to_owned) else {
                continue;
            };
            let contents = std::fs::read_to_string(&path).map_err(|e| e.to_string())?;
            let _ = std::fs::remove_file(&path);
            let mut args =
                match Args::parse_words(contents.split('\0').map(str::to_owned).collect()) {
                    Ok(args) => args,
                    Err(_) => {
                        acknowledge(&directory, &id, 1);
                        continue;
                    }
                };
            args.cancel = Some(directory.join(format!("{id}.cancel")));
            if directory.join("trace.on").exists() {
                args.trace_lanes = Some(directory.join(format!("{id}.lanes")));
            }
            if args.cancel.as_ref().unwrap().exists() {
                acknowledge(&directory, &id, -15);
                continue;
            }
            let active = Arc::clone(&active);
            let directory = directory.clone();
            active.fetch_add(1, Ordering::AcqRel);
            let count = Arc::clone(&active);
            std::thread::Builder::new()
                .name("scene-coordinator".into())
                .spawn(move || {
                    let mut notified = false;
                    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                        run(&args, || {
                            let code = if args.cancel.as_ref().unwrap().exists() { -15 } else { 0 };
                            acknowledge(&directory, &id, code);
                            notified = true;
                        })
                    }));
                    if !notified { acknowledge(&directory, &id, 1); }
                    active.fetch_sub(1, Ordering::Release);
                })
                .map_err(|e| {
                    count.fetch_sub(1, Ordering::Release);
                    e.to_string()
                })?;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}
