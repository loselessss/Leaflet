use super::{windows, Args};
use std::collections::HashMap;
use std::ffi::c_void;
use std::io::{self, Read, Write};
use std::{
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicBool, AtomicUsize, Ordering},
        Arc, Mutex,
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
                        super::run(&args, || {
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

const PIPE_REQ_MAGIC: u32 = 0x5053_464C; // "LFSP"
const PIPE_RES_MAGIC: u32 = 0x5253_464C; // "LFSR"
const PIPE_HEADER_LEN: usize = 24;
const PIPE_KIND_SUBMIT: u32 = 1;
const PIPE_KIND_CANCEL: u32 = 2;
const PIPE_KIND_SHUTDOWN: u32 = 3;

fn write_pipe_frame(out: &Arc<Mutex<io::Stdout>>, status: u32, seq: u64, payload: &[u8]) {
    let mut header = [0u8; PIPE_HEADER_LEN];
    header[0..4].copy_from_slice(&PIPE_RES_MAGIC.to_le_bytes());
    header[4..8].copy_from_slice(&status.to_le_bytes());
    header[8..16].copy_from_slice(&seq.to_le_bytes());
    header[16..24].copy_from_slice(&(payload.len() as u64).to_le_bytes());
    if let Ok(mut guard) = out.lock() {
        let _ = guard.write_all(&header);
        if !payload.is_empty() {
            let _ = guard.write_all(payload);
        }
        let _ = guard.flush();
    }
}

pub fn serve_pipe(parent: u32) -> Result<(), String> {
    let parent_raw = unsafe { OpenProcess(0x100000, 0, parent) } as usize;
    if parent_raw == 0 {
        return Err("scene pipe service parent unavailable".into());
    }
    std::thread::Builder::new()
        .name("scene-pipe-watchdog".into())
        .spawn(move || {
            let handle = parent_raw as *mut c_void;
            unsafe {
                WaitForSingleObject(handle, 0xFFFF_FFFF);
                CloseHandle(handle);
            }
            std::process::exit(0);
        })
        .map_err(|e| e.to_string())?;

    let active = Arc::new(AtomicUsize::new(0));
    let in_flight: Arc<Mutex<HashMap<u64, Arc<AtomicBool>>>> = Arc::new(Mutex::new(HashMap::new()));
    let stdout = Arc::new(Mutex::new(io::stdout()));
    let mut stdin = io::stdin().lock();
    let mut header = [0u8; PIPE_HEADER_LEN];

    loop {
        match stdin.read_exact(&mut header) {
            Ok(()) => {}
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => break,
            Err(e) => return Err(e.to_string()),
        }
        let magic = u32::from_le_bytes(header[0..4].try_into().unwrap());
        let kind = u32::from_le_bytes(header[4..8].try_into().unwrap());
        let seq = u64::from_le_bytes(header[8..16].try_into().unwrap());
        let argv_len = u32::from_le_bytes(header[16..20].try_into().unwrap()) as usize;
        let pw_len = u32::from_le_bytes(header[20..24].try_into().unwrap()) as usize;
        if magic != PIPE_REQ_MAGIC || argv_len > 65536 || pw_len > 4096 {
            return Err("invalid scene pipe request header".into());
        }
        let mut argv_bytes = vec![0u8; argv_len];
        if argv_len > 0 {
            stdin.read_exact(&mut argv_bytes).map_err(|e| e.to_string())?;
        }
        let mut pw_bytes = vec![0u8; pw_len];
        if pw_len > 0 {
            stdin.read_exact(&mut pw_bytes).map_err(|e| e.to_string())?;
        }
        match kind {
            PIPE_KIND_SHUTDOWN => {
                windows::zero_bytes(&mut pw_bytes);
                break;
            }
            PIPE_KIND_CANCEL => {
                windows::zero_bytes(&mut pw_bytes);
                if let Ok(map) = in_flight.lock() {
                    if let Some(flag) = map.get(&seq) {
                        flag.store(true, Ordering::Release);
                    }
                }
            }
            PIPE_KIND_SUBMIT => {
                let argv_str = match String::from_utf8(argv_bytes) {
                    Ok(s) => s,
                    Err(_) => {
                        windows::zero_bytes(&mut pw_bytes);
                        write_pipe_frame(&stdout, 1, seq, b"invalid UTF-8 argv");
                        continue;
                    }
                };
                let mut args = match Args::parse_words(argv_str.split('\0').map(str::to_owned).collect()) {
                    Ok(a) => a,
                    Err(e) => {
                        windows::zero_bytes(&mut pw_bytes);
                        write_pipe_frame(&stdout, 1, seq, e.as_bytes());
                        continue;
                    }
                };
                let password = if pw_bytes.is_empty() {
                    None
                } else {
                    match String::from_utf8(pw_bytes.clone()) {
                        Ok(s) => Some(s),
                        Err(_) => {
                            windows::zero_bytes(&mut pw_bytes);
                            write_pipe_frame(&stdout, 1, seq, b"invalid UTF-8 password");
                            continue;
                        }
                    }
                };
                windows::zero_bytes(&mut pw_bytes);
                let has_user_pw = password.as_deref().is_some_and(|s| !s.is_empty());
                args.memory_only = true;
                args.cancel = None;
                args.trace_lanes = None;
                args.stream_resources = false;
                if !has_user_pw {
                    args.cache = None;
                    args.key = None;
                    args.budget = 0;
                }
                args.password = password;
                let cancel_flag = Arc::new(AtomicBool::new(false));
                args.cancel_flag = Some(Arc::clone(&cancel_flag));

                while active.load(Ordering::Acquire) >= 8 {
                    std::thread::sleep(Duration::from_millis(2));
                }
                if let Ok(mut map) = in_flight.lock() {
                    map.insert(seq, cancel_flag);
                }
                active.fetch_add(1, Ordering::AcqRel);
                let active_c = Arc::clone(&active);
                let in_flight_c = Arc::clone(&in_flight);
                let stdout_c = Arc::clone(&stdout);
                std::thread::Builder::new()
                    .name("scene-pipe-coordinator".into())
                    .spawn(move || {
                        let mut sent = false;
                        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                            super::run_pipe(&args, |status, payload| {
                                sent = true;
                                write_pipe_frame(&stdout_c, status, seq, &payload);
                            });
                        }));
                        if !sent {
                            write_pipe_frame(&stdout_c, 1, seq, b"scene pipe worker panic");
                        }
                        if let Some(mut pw) = args.password {
                            // SAFETY: zeroing the owned UTF-8 buffer immediately before drop.
                            windows::zero_bytes(unsafe { pw.as_bytes_mut() });
                        }
                        if let Ok(mut map) = in_flight_c.lock() {
                            map.remove(&seq);
                        }
                        active_c.fetch_sub(1, Ordering::Release);
                    })
                    .map_err(|e| {
                        if let Ok(mut map) = in_flight.lock() {
                            map.remove(&seq);
                        }
                        active.fetch_sub(1, Ordering::Release);
                        e.to_string()
                    })?;
            }
            _ => {
                windows::zero_bytes(&mut pw_bytes);
                write_pipe_frame(&stdout, 1, seq, b"unknown scene pipe request kind");
            }
        }
    }
    // Wait briefly for active jobs to finish before closing stdout.
    for _ in 0..200 {
        if active.load(Ordering::Acquire) == 0 {
            break;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    Ok(())
}
