//! Single producer, single consumer. The inspector acknowledges each read
//! through its control pipe before a published ring range can be overwritten.
use pyo3::{buffer::PyBuffer, exceptions::PyValueError, prelude::*};
use std::collections::HashMap;
#[path = "../../profile_clock.rs"]
mod clock;
#[link(name = "kernel32")]
extern "system" {
    fn GetCurrentThread() -> isize;
    fn GetThreadTimes(
        thread: isize,
        created: *mut u64,
        exited: *mut u64,
        kernel: *mut u64,
        user: *mut u64,
    ) -> i32;
}
fn cpu_ns() -> u64 {
    let (mut a, mut b, mut k, mut u) = (0, 0, 0, 0);
    unsafe {
        GetThreadTimes(GetCurrentThread(), &mut a, &mut b, &mut k, &mut u);
    }
    (k + u) * 100
}
type Symbol = (u64, String, String, i32);
#[pyclass(unsendable)]
pub struct ProfileRecorder {
    buffer: PyBuffer<u8>,
    root: String,
    codes: HashMap<usize, (Py<PyAny>, u64)>,
    native: HashMap<String, u64>,
    symbols: Vec<Symbol>,
    next: u64,
    head: u64,
    tail: u64,
    published: u64,
    dropped: u64,
    depth: usize,
}
impl ProfileRecorder {
    fn python_id(&mut self, frame: &Bound<'_, PyAny>) -> PyResult<u64> {
        let code = frame.getattr("f_code")?;
        let key = code.as_ptr() as usize;
        if let Some((_, id)) = self.codes.get(&key) {
            return Ok(*id);
        }
        let path: String = code.getattr("co_filename")?.extract()?;
        let mut id = 1;
        if let Some(rel) = path
            .replace('/', "\\")
            .to_lowercase()
            .strip_prefix(&self.root)
        {
            if !rel.starts_with("dev_") {
                id = self.next;
                self.next += 1;
                self.symbols.push((
                    id,
                    rel.to_owned(),
                    code.getattr("co_name")?.extract()?,
                    code.getattr("co_firstlineno")?.extract()?,
                ));
            }
        }
        if self.codes.len() < 65536 {
            self.codes.insert(key, (code.unbind(), id));
        }
        Ok(id)
    }
    fn native_id(&mut self, arg: &Bound<'_, PyAny>) -> PyResult<u64> {
        let module = arg.getattr("__module__")?;
        let module = if module.is_none() {
            arg.getattr("__self__")?.get_type().getattr("__module__")?
        } else {
            module
        };
        if !module.eq("pdfeditor._path_packer")? {
            return Ok(1);
        }
        let name: String = arg.getattr("__qualname__")?.extract()?;
        if let Some(id) = self.native.get(&name) {
            return Ok(*id);
        }
        let id = self.next;
        self.next += 1;
        self.native.insert(name.clone(), id);
        self.symbols.push((id, String::new(), name, 0));
        Ok(id)
    }
}
#[pymethods]
impl ProfileRecorder {
    #[new]
    fn new(buffer: &Bound<'_, PyAny>, root: String) -> PyResult<Self> {
        let buffer = PyBuffer::<u8>::get(buffer)?;
        if buffer.readonly()
            || !buffer.is_c_contiguous()
            || buffer.len_bytes() < 24
            || buffer.len_bytes() % 24 != 0
        {
            return Err(PyValueError::new_err("invalid profiling ring"));
        }
        Ok(Self {
            buffer,
            root: root.replace('/', "\\").to_lowercase() + "\\",
            codes: HashMap::new(),
            native: HashMap::new(),
            symbols: Vec::new(),
            next: 2,
            head: 0,
            tail: 0,
            published: 0,
            dropped: 0,
            depth: 0,
        })
    }
    fn __call__(&mut self, frame: &Bound<'_, PyAny>, event: &str, arg: &Bound<'_, PyAny>) {
        // 0 closes a call; 1 is an anonymous nested call for exclusive time.
        let id = match event {
            "call" => self.python_id(frame).unwrap_or(1),
            "c_call" => self.native_id(arg).unwrap_or(1),
            "return" | "c_return" | "c_exception" => 0,
            _ => return,
        };
        if id == 0 {
            if self.depth == 0 {
                return;
            }
            self.depth -= 1;
        } else {
            if self.depth == 0 && id == 1 {
                return;
            }
            self.depth += 1;
        }
        let cap = (self.buffer.len_bytes() / 24) as u64;
        if self.head - self.tail >= cap {
            self.dropped += 1;
            return;
        }
        let record = [id, clock::now_ns(), cpu_ns()];
        // The writable buffer export pins the mapping. Each record fits one
        // checked slot; the consumer only sees ranges sent after publish().
        unsafe {
            self.buffer
                .buf_ptr()
                .cast::<u8>()
                .add((self.head % cap) as usize * 24)
                .cast::<[u64; 3]>()
                .write_unaligned(record);
        }
        self.head += 1;
    }
    fn publish(&mut self) -> (u64, u64, u64, Vec<Symbol>) {
        self.depth = 0;
        let first = self.published;
        self.published = self.head;
        (
            first,
            self.head,
            std::mem::take(&mut self.dropped),
            std::mem::take(&mut self.symbols),
        )
    }
    fn acknowledge(&mut self, end: u64) {
        if end <= self.published {
            self.tail = self.tail.max(end);
        }
    }
}
