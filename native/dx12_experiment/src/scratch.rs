use std::{
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    os::windows::{ffi::OsStringExt, fs::OpenOptionsExt},
    path::{Path, PathBuf},
    sync::{atomic::{AtomicU64, Ordering}, mpsc::{self, SyncSender}, OnceLock},
};
use windows::Win32::Graphics::Direct3D12::{ID3D12Device, ID3D12Resource};
use windows::Win32::Foundation::LUID;

pub const MAX_ENTRY: usize = 16 * 1024 * 1024;
const MAGIC: &[u8; 8] = b"LFDS\x01\0\0\0";
const HEADER: usize = 4096;
const PREFIX: usize = 80;
pub type Metadata = [u8; 32];
pub type Key = [u8; 32];
static VECTOR_HITS: AtomicU64 = AtomicU64::new(0);
static RASTER_HITS: AtomicU64 = AtomicU64::new(0);

pub fn record_hit(raster: bool) {
    (if raster { &RASTER_HITS } else { &VECTOR_HITS }).fetch_add(1, Ordering::Relaxed);
}

pub fn hits(raster: bool) -> u64 {
    (if raster { &RASTER_HITS } else { &VECTOR_HITS }).load(Ordering::Relaxed)
}

#[link(name = "bcrypt")]
extern "system" {
    fn BCryptHash(algorithm: usize, secret: *const u8, secret_len: u32,
                  input: *const u8, len: u32, output: *mut u8, output_len: u32) -> i32;
}

pub fn digest(bytes: &[u8]) -> Option<Key> {
    let mut result = [0; 32];
    // BCRYPT_SHA256_ALG_HANDLE is a thread-safe Windows 10 pseudo-handle.
    let status = unsafe { BCryptHash(0x41, std::ptr::null(), 0, bytes.as_ptr(),
                                     bytes.len().try_into().ok()?, result.as_mut_ptr(), 32) };
    (status >= 0).then_some(result)
}

fn checksum(bytes: &[u8]) -> u32 {
    bytes.chunks_exact(4).enumerate().fold(0, |sum, (index, word)| {
        let value = u32::from_le_bytes(word.try_into().unwrap()) ^ (index as u32).wrapping_mul(0x9e3779b9);
        (sum as u32) ^ ((value ^ (value >> 16)).wrapping_mul(0x85ebca6b)).rotate_left(index as u32 & 31)
    })
}

#[derive(Clone)]
pub struct Cache {
    root: PathBuf,
    budget: u64,
}

impl Cache {
    pub unsafe fn from_ffi(root: *const u16, len: usize, budget: u64) -> Option<Self> {
        if root.is_null() || len == 0 || len > 32767 || budget <= HEADER as u64 { return None; }
        let root = PathBuf::from(std::ffi::OsString::from_wide(std::slice::from_raw_parts(root, len)));
        root.is_absolute().then_some(Self { root, budget })
    }

    fn path(&self, key: Key) -> PathBuf {
        let name: String = key.iter().map(|byte| format!("{byte:02x}")).collect();
        self.root.join(name).with_extension("lfds")
    }

    pub fn contains(&self, key: Key) -> bool { self.path(key).is_file() }

    pub fn read(&self, key: Key) -> Option<Entry> {
        let path = self.path(key);
        // Keep the exact file generation open until DirectStorage opens its read handle.
        let mut file = OpenOptions::new().read(true).share_mode(1).open(&path).ok()?;
        let mut header = [0; PREFIX + 32];
        file.read_exact(&mut header).ok()?;
        if &header[..8] != MAGIC || header[8..40] != key || digest(&header[..PREFIX])? != header[PREFIX..] {
            return None;
        }
        let size = u32::from_le_bytes(header[40..44].try_into().ok()?);
        if size == 0 || size as usize > MAX_ENTRY || size % 4 != 0 ||
            file.metadata().ok()?.len() != HEADER as u64 + u64::from(size) { return None; }
        Some(Entry { path, file, size, checksum: u32::from_le_bytes(header[44..48].try_into().ok()?),
                     metadata: header[48..80].try_into().ok()? })
    }

    pub fn store(&self, key: Key, metadata: Metadata, bytes: Vec<u8>) {
        if bytes.is_empty() || bytes.len() > MAX_ENTRY || bytes.len() % 4 != 0 ||
            (bytes.len() + HEADER) as u64 > self.budget { return; }
        static SAVER: OnceLock<Option<SyncSender<WriteEntry>>> = OnceLock::new();
        let sender = SAVER.get_or_init(|| {
            let (tx, rx) = mpsc::sync_channel::<WriteEntry>(2);
            std::thread::Builder::new().name("Leaflet scratch writer".into()).spawn(move || {
                for entry in rx { let _ = entry.write(); }
            }).ok()?;
            Some(tx)
        });
        if let Some(sender) = sender {
            let _ = sender.try_send(WriteEntry { cache: self.clone(), key, metadata, bytes });
        }
    }
}

pub struct Entry {
    path: PathBuf,
    file: File,
    pub size: u32,
    pub checksum: u32,
    pub metadata: Metadata,
}

impl Entry {
    pub fn load(&self, device: &ID3D12Device, buffer: &ID3D12Resource) -> bool {
        runtime::read(device, &self.path, HEADER as u64, self.size, buffer)
    }

    pub fn used(self) {
        // Windows may disable atime updates. Update recency separately from the read handle.
        drop(self.file);
        if let Ok(file) = OpenOptions::new().write(true).open(&self.path) {
            let _ = file.set_modified(std::time::SystemTime::now());
        }
    }
}

struct WriteEntry { cache: Cache, key: Key, metadata: Metadata, bytes: Vec<u8> }

impl WriteEntry {
    fn write(self) -> std::io::Result<()> {
        fs::create_dir_all(&self.cache.root)?;
        let lock = OpenOptions::new().read(true).write(true).create(true).truncate(false)
            .open(self.cache.root.join("writer.lock"))?;
        if lock.try_lock().is_err() { return Ok(()); }
        let dest = self.cache.path(self.key);
        let mut size = (self.bytes.len() + HEADER) as u64;
        let mut old = Vec::new();
        for file in fs::read_dir(&self.cache.root)?.flatten() {
            if !file.file_type().is_ok_and(|kind| kind.is_file()) { continue; }
            let path = file.path();
            if path.extension().is_some_and(|ext| ext == "pending") {
                let _ = fs::remove_file(path);
                continue;
            }
            if path == dest || path.extension().is_none_or(|ext| ext != "lfds") { continue; }
            let meta = file.metadata()?;
            size += meta.len();
            old.push((meta.modified().ok(), meta.len(), path));
        }
        old.sort_unstable();
        for (_, len, path) in old {
            if size <= self.cache.budget { break; }
            if fs::remove_file(path).is_ok() { size -= len; }
        }
        if size > self.cache.budget { return Ok(()); }
        static SERIAL: AtomicU64 = AtomicU64::new(0);
        let temp = self.cache.root.join(format!("{}-{}.pending", std::process::id(), SERIAL.fetch_add(1, Ordering::Relaxed)));
        let result = (|| {
            let mut header = [0; HEADER];
            header[..8].copy_from_slice(MAGIC);
            header[8..40].copy_from_slice(&self.key);
            header[40..44].copy_from_slice(&(self.bytes.len() as u32).to_le_bytes());
            header[44..48].copy_from_slice(&checksum(&self.bytes).to_le_bytes());
            header[48..80].copy_from_slice(&self.metadata);
            let hash = digest(&header[..PREFIX]).ok_or_else(|| std::io::Error::other("Cannot hash scratch metadata"))?;
            header[PREFIX..PREFIX + 32].copy_from_slice(&hash);
            let mut file = OpenOptions::new().write(true).create_new(true).open(&temp)?;
            file.write_all(&header)?;
            file.write_all(&self.bytes)?;
            file.sync_all()?;
            drop(file);
            fs::rename(&temp, dest)
        })();
        if result.is_err() { let _ = fs::remove_file(temp); }
        result
    }
}

pub use runtime::{probe, ready_adapter};

#[cfg(leaflet_direct_storage)]
mod runtime {
    use super::*;
    use std::{collections::HashMap, ffi::c_void, os::windows::ffi::OsStrExt, sync::Mutex};
    use windows::core::Interface;

    extern "C" {
        fn leaflet_storage_create(device: *mut c_void) -> *mut c_void;
        fn leaflet_storage_destroy(queue: *mut c_void);
        fn leaflet_storage_read(queue: *mut c_void, path: *const u16, offset: u64,
                                size: u32, buffer: *mut c_void) -> i32;
    }

    struct Queue(*mut c_void);
    // DirectStorage is free-threaded. All submissions on each queue are serialized by QUEUES.
    unsafe impl Send for Queue {}
    impl Drop for Queue {
        fn drop(&mut self) { unsafe { leaflet_storage_destroy(self.0) }; }
    }
    type Adapter = (u32, i32);
    static QUEUES: std::sync::LazyLock<Mutex<HashMap<Adapter, Option<Queue>>>> =
        std::sync::LazyLock::new(|| Mutex::new(HashMap::new()));

    fn adapter(device: &ID3D12Device) -> Adapter {
        let luid = unsafe { device.GetAdapterLuid() };
        (luid.LowPart, luid.HighPart)
    }

    fn enabled() -> bool {
        static ENABLED: OnceLock<bool> = OnceLock::new();
        *ENABLED.get_or_init(|| std::env::var_os("LEAFLET_DIRECT_STORAGE").as_deref() != Some(std::ffi::OsStr::new("0")))
    }

    pub fn probe(device: &ID3D12Device) -> bool {
        if !enabled() { return false; }
        let Ok(mut queues) = QUEUES.lock() else { return false; };
        queues.entry(adapter(device)).or_insert_with(|| {
            let queue = unsafe { leaflet_storage_create(device.as_raw()) };
            (!queue.is_null()).then_some(Queue(queue))
        }).is_some()
    }

    #[allow(dead_code)]
    pub fn ready(device: &ID3D12Device) -> bool {
        ready_adapter(unsafe { device.GetAdapterLuid() })
    }

    pub fn ready_adapter(luid: LUID) -> bool {
        enabled() && QUEUES.try_lock().is_ok_and(|queues|
            queues.get(&(luid.LowPart, luid.HighPart)).is_some_and(Option::is_some))
    }

    pub fn read(device: &ID3D12Device, path: &Path, offset: u64, size: u32, buffer: &ID3D12Resource) -> bool {
        let Some(guard) = QUEUES.try_lock().ok() else { return false; };
        let Some(Some(queue)) = guard.get(&adapter(device)) else { return false; };
        let name: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
        unsafe { leaflet_storage_read(queue.0, name.as_ptr(), offset, size, buffer.as_raw()) == 1 }
    }
}

#[cfg(not(leaflet_direct_storage))]
mod runtime {
    use super::*;
    pub fn probe(_: &ID3D12Device) -> bool { false }
    #[allow(dead_code)]
    pub fn ready(_: &ID3D12Device) -> bool { false }
    pub fn ready_adapter(_: LUID) -> bool { false }
    pub fn read(_: &ID3D12Device, _: &Path, _: u64, _: u32, _: &ID3D12Resource) -> bool { false }
}
