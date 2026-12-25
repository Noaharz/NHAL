//! Rust-Bindings für NHAL.
//!
//! Wie in C: Die App fordert Features mit Version an, `Context::new` startet
//! NHAL, danach holt man jede Funktionstabelle einmal. Fehlt ein Pflicht-
//! Feature, kommt ein [`Error`] mit dem Grund. Es gibt höchstens einen
//! aktiven Kontext pro Prozess (sonst `Code::Busy`).
//!
//! Abgedeckt sind der Kern, `time.monotonic`, `sys.info`, `fs.file`,
//! `fs.async_read`, `fs.nworld`, `compute.tensor_basic`, `net.tls` und
//! `text.truetype`; weitere Features folgen demselben Muster ([`Feature`] +
//! sichere Hülle).

pub mod sys;

use std::ffi::CStr;
use std::fmt;
use std::marker::PhantomData;
use std::ffi::CString;
use std::os::raw::{c_char, c_int};

/// Fehlerart, wie `nhal_code`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Code {
    InvalidArgument,
    Unsupported,
    Unavailable,
    OutOfMemory,
    Io,
    NotFound,
    Busy,
    Unknown(i32),
}

impl Code {
    fn from_raw(c: sys::nhal_code) -> Code {
        match c {
            sys::NHAL_ERR_INVALID_ARGUMENT => Code::InvalidArgument,
            sys::NHAL_ERR_UNSUPPORTED => Code::Unsupported,
            sys::NHAL_ERR_UNAVAILABLE => Code::Unavailable,
            sys::NHAL_ERR_OUT_OF_MEMORY => Code::OutOfMemory,
            sys::NHAL_ERR_IO => Code::Io,
            sys::NHAL_ERR_NOT_FOUND => Code::NotFound,
            sys::NHAL_ERR_BUSY => Code::Busy,
            other => Code::Unknown(other),
        }
    }
}

/// Fehler mit Grund (Klartext von NHAL) und betroffenem Feature.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub code: Code,
    pub feature: Option<String>,
    pub reason: String,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match &self.feature {
            Some(name) => write!(f, "{:?} ({}): {}", self.code, name, self.reason),
            None => write!(f, "{:?}: {}", self.code, self.reason),
        }
    }
}

impl std::error::Error for Error {}

fn text(p: *const c_char) -> String {
    if p.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
}

fn check(s: sys::nhal_status) -> Result<(), Error> {
    if s.code == sys::NHAL_OK {
        return Ok(());
    }
    let feature = feature_name(s.feature);
    Err(Error { code: Code::from_raw(s.code), feature, reason: text(s.reason) })
}

/// Fehler für eine Funktion, die das Backend (noch) nicht hat.
fn missing(feature: &str, what: &str) -> Error {
    Error { code: Code::Unsupported, feature: Some(feature.to_string()), reason: format!("{what} fehlt in diesem Backend") }
}

/// Name eines Features (z. B. "time.monotonic"); None ohne Feature.
fn feature_name(id: sys::nhal_feature_id) -> Option<String> {
    if id == sys::NHAL_FEATURE_NONE {
        return None;
    }
    let p = unsafe { sys::nhal_feature_name(id) };
    if p.is_null() { None } else { Some(text(p)) }
}

/// Plattform dieses Builds ("macos", "linux", "windows", "web", "xernel").
pub fn platform() -> String {
    text(unsafe { sys::nhal_platform_name() })
}

/// Ein Feature mit fester Version und seiner Funktionstabelle.
pub trait Feature {
    const NAME: &'static str;
    const VERSION: u32;
    type Table;
    fn id() -> sys::nhal_feature_id {
        sys::feature_id(Self::NAME)
    }
}

/// Wunsch an NHAL: Feature nach Name, Version und ob es Pflicht ist.
#[derive(Clone, Copy, Debug)]
pub struct Request {
    pub name: &'static str,
    pub version: u32,
    pub required: bool,
}

impl Request {
    pub fn required<F: Feature>() -> Request {
        Request { name: F::NAME, version: F::VERSION, required: true }
    }
    pub fn optional<F: Feature>() -> Request {
        Request { name: F::NAME, version: F::VERSION, required: false }
    }
}

/// Was NHAL über ein Feature in diesem Kontext weiß.
#[derive(Clone, Debug)]
pub struct FeatureInfo {
    pub name: String,
    pub version: u32,
    pub in_build: bool,
    pub native: bool,
    pub active: bool,
    pub reason: Option<String>,
}

/// Ein laufender NHAL-Kontext; `Drop` fährt NHAL herunter.
pub struct Context {
    raw: *mut sys::nhal_context,
    _not_send: PhantomData<*mut ()>,
}

impl Context {
    /// Startet NHAL mit genau diesen Features.
    pub fn new(requests: &[Request]) -> Result<Context, Error> {
        let raw: Vec<sys::nhal_request> = requests
            .iter()
            .map(|r| sys::nhal_request {
                feature: sys::feature_id(r.name),
                version: r.version,
                need: if r.required { sys::NHAL_REQUIRED } else { sys::NHAL_OPTIONAL },
            })
            .collect();
        let manifest = sys::nhal_manifest { requests: raw.as_ptr(), count: raw.len() };
        Self::start(&manifest)
    }

    /// Startet NHAL mit dem Manifest, das beim Bauen galt (NHAL_MANIFEST).
    pub fn from_build_manifest() -> Result<Context, Error> {
        let m = unsafe { sys::nhal_build_manifest() };
        Self::start(unsafe { &*m })
    }

    fn start(manifest: &sys::nhal_manifest) -> Result<Context, Error> {
        let info = sys::nhal_init_info {
            struct_size: std::mem::size_of::<sys::nhal_init_info>() as u32,
            manifest,
            allocator: std::ptr::null(),
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { sys::nhal_init(&info, &mut raw) })?;
        Ok(Context { raw, _not_send: PhantomData })
    }

    /// Funktionstabelle eines aktiven Features; `None`, wenn es nicht läuft.
    pub fn table<F: Feature>(&self) -> Option<&F::Table> {
        let p = unsafe { sys::nhal_get(self.raw, F::id(), F::VERSION) } as *const F::Table;
        unsafe { p.as_ref() }
    }

    pub fn query(&self, name: &str) -> Option<FeatureInfo> {
        let mut info: sys::nhal_feature_info = unsafe { std::mem::zeroed() };
        if !unsafe { sys::nhal_query(self.raw, sys::feature_id(name), &mut info) } {
            return None;
        }
        Some(FeatureInfo {
            name: text(info.name),
            version: info.version,
            in_build: info.version != 0,
            native: info.support == 2,
            active: info.active,
            reason: if info.status.code == sys::NHAL_OK { None } else { Some(text(info.status.reason)) },
        })
    }

    /// Die Uhr aus time.monotonic, falls aktiv.
    pub fn clock(&self) -> Option<Clock<'_>> {
        self.table::<TimeMonotonic>().map(|t| Clock { table: t })
    }

    /// Systemdaten aus sys.info, falls aktiv.
    pub fn system_info(&self) -> Option<Result<SystemInfo, Error>> {
        self.table::<SysInfo>().map(|t| {
            let mut d: sys::nhal_sys_info_data = unsafe { std::mem::zeroed() };
            check(unsafe { (t.get)(&mut d) })?;
            let s = |a: &[c_char]| text(a.as_ptr());
            Ok(SystemInfo {
                os_name: s(&d.os_name),
                os_version: s(&d.os_version),
                arch: s(&d.arch),
                cpu_name: s(&d.cpu_name),
                logical_cores: d.logical_cores,
                physical_cores: d.physical_cores,
                memory_bytes: d.memory_bytes,
                memory_is_estimate: d.memory_is_estimate,
                page_size: d.page_size,
                cache_line: d.cache_line,
            })
        })
    }
}

impl Context {
    /// Belegter Arbeitsspeicher des eigenen Prozesses in Bytes (sys.process), falls aktiv.
    pub fn resident_bytes(&self) -> Option<Result<u64, Error>> {
        self.table::<SysProcess>().map(|t| {
            let mut v = 0u64;
            check(unsafe { (t.resident_bytes)(&mut v) })?;
            Ok(v)
        })
    }
}

impl Drop for Context {
    fn drop(&mut self) {
        unsafe { sys::nhal_shutdown(self.raw) };
    }
}

/* ── time.monotonic ─────────────────────────────────────────────────────── */

pub struct TimeMonotonic;
impl Feature for TimeMonotonic {
    const NAME: &'static str = "time.monotonic";
    const VERSION: u32 = 1;
    type Table = sys::nhal_time_monotonic_v1;
}

/// Monotone Uhr in Nanosekunden; nur gültig, solange der Kontext lebt.
#[derive(Clone, Copy)]
pub struct Clock<'a> {
    table: &'a sys::nhal_time_monotonic_v1,
}

impl Clock<'_> {
    pub fn now_ns(&self) -> u64 {
        unsafe { (self.table.now_ns)() }
    }
    pub fn resolution_ns(&self) -> u64 {
        unsafe { (self.table.resolution_ns)() }
    }
}

/* ── sys.info ───────────────────────────────────────────────────────────── */

pub struct SysInfo;
impl Feature for SysInfo {
    const NAME: &'static str = "sys.info";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_info_v1;
}

/* ── sys.process ────────────────────────────────────────────────────────── */

pub struct SysProcess;
impl Feature for SysProcess {
    const NAME: &'static str = "sys.process";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_process_v1;
}

#[derive(Clone, Debug)]
pub struct SystemInfo {
    pub os_name: String,
    pub os_version: String,
    pub arch: String,
    pub cpu_name: String,
    pub logical_cores: u32,
    pub physical_cores: u32,
    pub memory_bytes: u64,
    pub memory_is_estimate: bool,
    pub page_size: u32,
    pub cache_line: u32,
}

/* ── fs.file ────────────────────────────────────────────────────────────── */

pub struct FsFile;
impl Feature for FsFile {
    const NAME: &'static str = "fs.file";
    const VERSION: u32 = 1;
    type Table = sys::nhal_fs_file_v1;
}

/// Öffnen wie `NHAL_FILE_*` (kombinierbar).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct OpenFlags(pub u32);
impl OpenFlags {
    pub const READ: OpenFlags = OpenFlags(sys::NHAL_FILE_READ);
    pub const WRITE: OpenFlags = OpenFlags(sys::NHAL_FILE_WRITE);
    pub const CREATE: OpenFlags = OpenFlags(sys::NHAL_FILE_CREATE);
    pub const TRUNCATE: OpenFlags = OpenFlags(sys::NHAL_FILE_TRUNCATE);
    pub const APPEND: OpenFlags = OpenFlags(sys::NHAL_FILE_APPEND);
    pub const EXCLUSIVE: OpenFlags = OpenFlags(sys::NHAL_FILE_EXCLUSIVE);
}
impl std::ops::BitOr for OpenFlags {
    type Output = OpenFlags;
    fn bitor(self, o: OpenFlags) -> OpenFlags {
        OpenFlags(self.0 | o.0)
    }
}

/// Bezugspunkt für `File::seek`.
#[derive(Clone, Copy, Debug)]
pub enum SeekFrom {
    Start(i64),
    Current(i64),
    End(i64),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DirEntry {
    pub name: String,
    pub is_dir: bool,
    pub size: u64,
}

fn c_path(path: &str) -> Result<std::ffi::CString, Error> {
    std::ffi::CString::new(path).map_err(|_| Error {
        code: Code::InvalidArgument,
        feature: Some(FsFile::NAME.to_string()),
        reason: "Pfad enthält ein Nullbyte".to_string(),
    })
}

/// Dateien und Ordner aus fs.file; gültig, solange der Kontext lebt.
#[derive(Clone, Copy)]
pub struct Files<'a> {
    table: &'a sys::nhal_fs_file_v1,
}

impl<'a> Files<'a> {
    pub fn open(&self, path: &str, flags: OpenFlags) -> Result<File<'a>, Error> {
        let p = c_path(path)?;
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.open)(p.as_ptr(), flags.0, &mut raw) })?;
        Ok(File { table: self.table, raw })
    }

    /// Ganze Datei lesen.
    pub fn read_all(&self, path: &str) -> Result<Vec<u8>, Error> {
        let mut f = self.open(path, OpenFlags::READ)?;
        let mut out = vec![0u8; f.size()? as usize];
        let mut have = 0;
        while have < out.len() {
            let n = f.read(&mut out[have..])?;
            if n == 0 {
                break;
            }
            have += n;
        }
        out.truncate(have);
        Ok(out)
    }

    /// Datei anlegen bzw. ersetzen.
    pub fn write_all(&self, path: &str, data: &[u8]) -> Result<(), Error> {
        let mut f = self.open(path, OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::TRUNCATE)?;
        f.write(data)
    }

    /// Gibt es den Pfad nicht, ist das kein Fehler (`exists == false`).
    pub fn stat(&self, path: &str) -> Result<sys::nhal_file_stat, Error> {
        let p = c_path(path)?;
        let mut st = sys::nhal_file_stat::default();
        check(unsafe { (self.table.stat)(p.as_ptr(), &mut st) })?;
        Ok(st)
    }

    pub fn list_dir(&self, path: &str) -> Result<Vec<DirEntry>, Error> {
        unsafe extern "C" fn collect(user: *mut std::os::raw::c_void, e: *const sys::nhal_dir_entry) -> bool {
            let v = unsafe { &mut *(user as *mut Vec<DirEntry>) };
            let e = unsafe { &*e };
            v.push(DirEntry { name: text(e.name), is_dir: e.is_dir, size: e.size });
            true
        }
        let p = c_path(path)?;
        let mut v: Vec<DirEntry> = Vec::new();
        check(unsafe { (self.table.list_dir)(p.as_ptr(), collect, &mut v as *mut _ as *mut _) })?;
        v.sort_by(|a, b| a.name.cmp(&b.name));
        Ok(v)
    }

    pub fn make_dir(&self, path: &str) -> Result<(), Error> {
        let p = c_path(path)?;
        check(unsafe { (self.table.make_dir)(p.as_ptr()) })
    }

    pub fn remove(&self, path: &str) -> Result<(), Error> {
        let p = c_path(path)?;
        check(unsafe { (self.table.remove)(p.as_ptr()) })
    }

    /// Umbenennen oder verschieben; eine vorhandene Zieldatei wird atomar ersetzt (sicher speichern:
    /// Zwischendatei schreiben, `sync`, dann `rename`). Ältere Bibliotheken: `Code::Unsupported`.
    pub fn rename(&self, from: &str, to: &str) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_fs_file_v1, rename) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing("fs.file", "rename"));
        }
        let f = c_path(from)?;
        let t = c_path(to)?;
        check(unsafe { (self.table.rename)(f.as_ptr(), t.as_ptr()) })
    }

    /// Hat das Backend sync_dir, Rechte, Links und Sperren? Sonst melden diese `Code::Unsupported`.
    pub fn has_ext(&self) -> bool {
        fs_has_ext(self.table)
    }

    /// Ordner selbst festschreiben (nach `rename`, damit der neue Name einen Stromausfall übersteht).
    pub fn sync_dir(&self, path: &str) -> Result<(), Error> {
        ext(self.table, "sync_dir")?;
        let p = c_path(path)?;
        check(unsafe { (self.table.sync_dir)(p.as_ptr()) })
    }

    /// Zugriffsrechte als Unix-Bits (0o777); Windows kennt nur den Schreibschutz.
    pub fn mode(&self, path: &str) -> Result<u32, Error> {
        ext(self.table, "get_mode")?;
        let p = c_path(path)?;
        let mut m = 0u32;
        check(unsafe { (self.table.get_mode)(p.as_ptr(), &mut m) })?;
        Ok(m)
    }

    pub fn set_mode(&self, path: &str, mode: u32) -> Result<(), Error> {
        ext(self.table, "set_mode")?;
        let p = c_path(path)?;
        check(unsafe { (self.table.set_mode)(p.as_ptr(), mode) })
    }

    /// Symbolischen Link `link_path` anlegen, der auf `target` zeigt.
    pub fn make_link(&self, target: &str, link_path: &str) -> Result<(), Error> {
        ext(self.table, "make_link")?;
        let t = c_path(target)?;
        let l = c_path(link_path)?;
        check(unsafe { (self.table.make_link)(t.as_ptr(), l.as_ptr()) })
    }

    /// Ziel eines symbolischen Links, wie es angelegt wurde.
    pub fn read_link(&self, link_path: &str) -> Result<String, Error> {
        ext(self.table, "read_link")?;
        let l = c_path(link_path)?;
        let mut len = 0usize;
        let mut buf = vec![0u8; 256];
        loop {
            let st = unsafe { (self.table.read_link)(l.as_ptr(), buf.as_mut_ptr().cast(), buf.len(), &mut len) };
            if st.code == sys::NHAL_ERR_INVALID_ARGUMENT && len + 1 > buf.len() {
                buf.resize(len + 1, 0);
                continue;
            }
            check(st)?;
            buf.truncate(len);
            return Ok(String::from_utf8_lossy(&buf).into_owned());
        }
    }

    /// Ist der Pfad selbst ein symbolischer Link?
    pub fn is_link(&self, path: &str) -> Result<bool, Error> {
        ext(self.table, "is_link")?;
        let p = c_path(path)?;
        let mut v = false;
        check(unsafe { (self.table.is_link)(p.as_ptr(), &mut v) })?;
        Ok(v)
    }
}

fn fs_has_ext(t: &sys::nhal_fs_file_v1) -> bool {
    let end = std::mem::offset_of!(sys::nhal_fs_file_v1, unlock) + std::mem::size_of::<usize>();
    t.struct_size as usize >= end
}

fn ext(t: &sys::nhal_fs_file_v1, what: &str) -> Result<(), Error> {
    if fs_has_ext(t) { Ok(()) } else { Err(missing(FsFile::NAME, what)) }
}

/// Offene Datei; `Drop` schließt sie.
pub struct File<'a> {
    table: &'a sys::nhal_fs_file_v1,
    raw: *mut sys::nhal_file,
}

impl File<'_> {
    /// Liest bis zu `buf.len()` Bytes; 0 = Ende.
    pub fn read(&mut self, buf: &mut [u8]) -> Result<usize, Error> {
        let mut done = 0usize;
        check(unsafe { (self.table.read)(self.raw, buf.as_mut_ptr().cast(), buf.len(), &mut done) })?;
        Ok(done)
    }
    pub fn write(&mut self, data: &[u8]) -> Result<(), Error> {
        check(unsafe { (self.table.write)(self.raw, data.as_ptr().cast(), data.len()) })
    }
    pub fn seek(&mut self, to: SeekFrom) -> Result<u64, Error> {
        let (off, origin) = match to {
            SeekFrom::Start(o) => (o, 0),
            SeekFrom::Current(o) => (o, 1),
            SeekFrom::End(o) => (o, 2),
        };
        let mut pos = 0u64;
        check(unsafe { (self.table.seek)(self.raw, off, origin, &mut pos) })?;
        Ok(pos)
    }
    pub fn size(&mut self) -> Result<u64, Error> {
        let mut s = 0u64;
        check(unsafe { (self.table.size)(self.raw, &mut s) })?;
        Ok(s)
    }
    pub fn sync(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.sync)(self.raw) })
    }
    /// Ganze Datei sperren: `exclusive` = allein, sonst geteilt; ohne `wait` sofort `Code::Busy`, wenn belegt.
    pub fn lock(&mut self, exclusive: bool, wait: bool) -> Result<(), Error> {
        ext(self.table, "lock")?;
        check(unsafe { (self.table.lock)(self.raw, exclusive, wait) })
    }
    pub fn unlock(&mut self) -> Result<(), Error> {
        ext(self.table, "unlock")?;
        check(unsafe { (self.table.unlock)(self.raw) })
    }
}

impl Drop for File<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── compute.tensor_basic ───────────────────────────────────────────────── */

pub struct TensorBasic;
impl Feature for TensorBasic {
    const NAME: &'static str = "compute.tensor_basic";
    const VERSION: u32 = 1;
    type Table = sys::nhal_compute_tensor_basic_v1;
}

/// float32-Tensor mit eigener Form (Rang 1–4), dicht und zeilenweise.
#[derive(Clone, Debug, PartialEq)]
pub struct Tensor {
    pub shape: Vec<u32>,
    pub data: Vec<f32>,
}

impl Tensor {
    pub fn new(shape: &[u32], data: Vec<f32>) -> Tensor {
        Tensor { shape: shape.to_vec(), data }
    }
    pub fn zeros(shape: &[u32]) -> Tensor {
        let n = shape.iter().map(|&s| s as usize).product();
        Tensor { shape: shape.to_vec(), data: vec![0.0; n] }
    }
    fn raw(&self) -> sys::nhal_tensor {
        let mut shape = [0u32; sys::NHAL_TENSOR_MAX_RANK];
        for (i, s) in self.shape.iter().take(sys::NHAL_TENSOR_MAX_RANK).enumerate() {
            shape[i] = *s;
        }
        sys::nhal_tensor { data: self.data.as_ptr() as *mut f32, rank: self.shape.len() as u32, shape }
    }
    fn raw_mut(&mut self) -> sys::nhal_tensor {
        let mut r = self.raw();
        r.data = self.data.as_mut_ptr();
        r
    }
}

/// Rechenarten aus compute.tensor_basic; das Ergebnis ist ein neuer Tensor.
#[derive(Clone, Copy)]
pub struct Tensors<'a> {
    table: &'a sys::nhal_compute_tensor_basic_v1,
}

impl Tensors<'_> {
    pub fn matmul(&self, a: &Tensor, b: &Tensor, transpose_a: bool, transpose_b: bool) -> Result<Tensor, Error> {
        let m = if transpose_a { a.shape.get(1) } else { a.shape.first() }.copied().unwrap_or(0);
        let n = if transpose_b { b.shape.first() } else { b.shape.get(1) }.copied().unwrap_or(0);
        let mut out = Tensor::zeros(&[m, n]);
        let flags = (if transpose_a { sys::NHAL_TENSOR_TRANSPOSE_A } else { 0 })
            | (if transpose_b { sys::NHAL_TENSOR_TRANSPOSE_B } else { 0 });
        let (ra, rb, mut ro) = (a.raw(), b.raw(), out.raw_mut());
        check(unsafe { (self.table.matmul)(&ra, &rb, &mut ro, flags) })?;
        Ok(out)
    }
    fn binary(
        &self,
        f: unsafe extern "C" fn(*const sys::nhal_tensor, *const sys::nhal_tensor, *mut sys::nhal_tensor) -> sys::nhal_status,
        a: &Tensor,
        b: &Tensor,
    ) -> Result<Tensor, Error> {
        let mut out = Tensor::zeros(&a.shape);
        let (ra, rb, mut ro) = (a.raw(), b.raw(), out.raw_mut());
        check(unsafe { f(&ra, &rb, &mut ro) })?;
        Ok(out)
    }
    fn unary(
        &self,
        f: unsafe extern "C" fn(*const sys::nhal_tensor, *mut sys::nhal_tensor) -> sys::nhal_status,
        a: &Tensor,
        shape: &[u32],
    ) -> Result<Tensor, Error> {
        let mut out = Tensor::zeros(shape);
        let (ra, mut ro) = (a.raw(), out.raw_mut());
        check(unsafe { f(&ra, &mut ro) })?;
        Ok(out)
    }
    pub fn add(&self, a: &Tensor, b: &Tensor) -> Result<Tensor, Error> {
        self.binary(self.table.add, a, b)
    }
    pub fn mul(&self, a: &Tensor, b: &Tensor) -> Result<Tensor, Error> {
        self.binary(self.table.mul, a, b)
    }
    pub fn scale(&self, a: &Tensor, factor: f32) -> Result<Tensor, Error> {
        let mut out = Tensor::zeros(&a.shape);
        let (ra, mut ro) = (a.raw(), out.raw_mut());
        check(unsafe { (self.table.scale)(&ra, factor, &mut ro) })?;
        Ok(out)
    }
    pub fn relu(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.unary(self.table.relu, a, &a.shape)
    }
    pub fn softmax(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.unary(self.table.softmax, a, &a.shape)
    }
    /// Summe über die letzte Achse.
    pub fn sum_last(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.unary(self.table.sum_last, a, &Self::without_last(a))
    }

    fn without_last(a: &Tensor) -> Vec<u32> {
        if a.shape.len() > 1 { a.shape[..a.shape.len() - 1].to_vec() } else { vec![1] }
    }
    /// Neuere Einträge gibt es nur, wenn die Tabelle lang genug ist (`struct_size`).
    fn has(&self, end: usize) -> Result<(), Error> {
        if self.table.struct_size as usize >= end {
            return Ok(());
        }
        Err(Error {
            code: Code::Unsupported,
            feature: Some(TensorBasic::NAME.to_string()),
            reason: "Diese NHAL-Bibliothek ist älter und kennt die Rechenart nicht".to_string(),
        })
    }
    fn end_of(offset: usize) -> usize {
        offset + std::mem::size_of::<usize>()
    }

    pub fn sub(&self, a: &Tensor, b: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, sub)))?;
        self.binary(self.table.sub, a, b)
    }
    pub fn div(&self, a: &Tensor, b: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, div)))?;
        self.binary(self.table.div, a, b)
    }
    pub fn sigmoid(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, sigmoid)))?;
        self.unary(self.table.sigmoid, a, &a.shape)
    }
    pub fn tanh(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, tanh_op)))?;
        self.unary(self.table.tanh_op, a, &a.shape)
    }
    /// GELU in der tanh-Näherung.
    pub fn gelu(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, gelu)))?;
        self.unary(self.table.gelu, a, &a.shape)
    }
    /// Über die letzte Achse normieren: (x − Mittel) / √(Varianz + eps).
    pub fn layer_norm(&self, a: &Tensor, eps: f32) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, layer_norm)))?;
        let mut out = Tensor::zeros(&a.shape);
        let (ra, mut ro) = (a.raw(), out.raw_mut());
        check(unsafe { (self.table.layer_norm)(&ra, eps, &mut ro) })?;
        Ok(out)
    }
    /// Maximum über die letzte Achse.
    pub fn max_last(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, max_last)))?;
        self.unary(self.table.max_last, a, &Self::without_last(a))
    }
    /// Rang 2: [M, N] → [N, M].
    pub fn transpose(&self, a: &Tensor) -> Result<Tensor, Error> {
        self.has(Self::end_of(std::mem::offset_of!(sys::nhal_compute_tensor_basic_v1, transpose)))?;
        let shape: Vec<u32> = if a.shape.len() == 2 { vec![a.shape[1], a.shape[0]] } else { a.shape.clone() };
        self.unary(self.table.transpose, a, &shape)
    }
}

/* ── net.tls ────────────────────────────────────────────────────────────── */

pub struct NetTls;
impl Feature for NetTls {
    const NAME: &'static str = "net.tls";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_tls_v1;
}

/// TLS-Client aus net.tls; gültig, solange der Kontext lebt.
#[derive(Clone, Copy)]
pub struct Tls<'a> {
    table: &'a sys::nhal_net_tls_v1,
}

/// Bereitschaft aus `TlsStream::wait`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Ready {
    pub readable: bool,
    pub writable: bool,
}

impl<'a> Tls<'a> {
    /// Verbindung anstoßen (kehrt sofort zurück; nur die Namensauflösung blockiert).
    /// `ca_file` fügt eigene Wurzeln hinzu, `server_name` ersetzt den Namen für SNI und Prüfung.
    pub fn connect(&self, host: &str, port: u16, ca_file: Option<&str>, server_name: Option<&str>) -> Result<TlsStream<'a>, Error> {
        let h = c_path(host)?;
        let ca = ca_file.map(c_path).transpose()?;
        let sn = server_name.map(c_path).transpose()?;
        let o = sys::nhal_tls_options {
            struct_size: std::mem::size_of::<sys::nhal_tls_options>() as u32,
            ca_file: ca.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
            server_name: sn.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.connect)(h.as_ptr(), port, &o, &mut raw) })?;
        Ok(TlsStream { table: self.table, raw })
    }
    /// Gibt es den Server-Teil (listen/accept) in diesem Backend?
    pub fn has_server(&self) -> bool {
        let end = std::mem::offset_of!(sys::nhal_net_tls_v1, listener_close) + std::mem::size_of::<usize>();
        self.table.struct_size as usize >= end
    }
    /// TLS-Server: Zertifikat und unverschlüsselter Schlüssel als PEM-Dateien.
    /// Port 0 = vom System gewählt (`TlsListener::address` verrät ihn); `backlog` 0 = Systemstandard.
    pub fn listen(&self, bind: &Address, backlog: u32, cert_file: &str, key_file: &str) -> Result<TlsListener<'a>, Error> {
        if !self.has_server() {
            return Err(missing("net.tls", "listen"));
        }
        let (c, k) = (c_path(cert_file)?, c_path(key_file)?);
        let o = sys::nhal_tls_server_options {
            struct_size: std::mem::size_of::<sys::nhal_tls_server_options>() as u32,
            cert_file: c.as_ptr(),
            key_file: k.as_ptr(),
        };
        let raw_bind = bind.to_raw();
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.listen)(&raw_bind, backlog, &o, &mut raw) })?;
        Ok(TlsListener { table: self.table, raw })
    }
}

/// Lauschender TLS-Server; `Drop` schließt ihn (angenommene Verbindungen bleiben offen).
pub struct TlsListener<'a> {
    table: &'a sys::nhal_net_tls_v1,
    raw: *mut sys::nhal_tls_listener,
}

impl<'a> TlsListener<'a> {
    /// Wartende Verbindung annehmen; `Busy` = niemand wartet. Der Handshake läuft danach
    /// wie beim Client weiter (`TlsStream::state` / `wait`).
    pub fn accept(&mut self) -> Result<(TlsStream<'a>, Address), Error> {
        let mut s = std::ptr::null_mut();
        let mut peer = empty_address();
        check(unsafe { (self.table.accept)(self.raw, &mut s, &mut peer) })?;
        Ok((TlsStream { table: self.table, raw: s }, Address::from_raw(&peer)))
    }
    /// Wartet bis zu `timeout_ns` auf eine Verbindung; `Busy` = Zeit um.
    pub fn wait(&mut self, timeout_ns: u64) -> Result<(), Error> {
        check(unsafe { (self.table.listener_wait)(self.raw, timeout_ns) })
    }
    pub fn address(&mut self) -> Result<Address, Error> {
        let mut a = empty_address();
        check(unsafe { (self.table.listener_address)(self.raw, &mut a) })?;
        Ok(Address::from_raw(&a))
    }
}

impl Drop for TlsListener<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.listener_close)(self.raw) };
    }
}

/// Offene TLS-Verbindung; `Drop` schließt sie. Fehler wie in C: `Code::Busy` = gerade nicht.
pub struct TlsStream<'a> {
    table: &'a sys::nhal_net_tls_v1,
    raw: *mut sys::nhal_tls_stream,
}

impl TlsStream<'_> {
    /// Ok = bereit; `Busy` = Aufbau läuft; `Unavailable`/`Io` = gescheitert oder beendet.
    pub fn state(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.state)(self.raw) })
    }
    pub fn send(&mut self, data: &[u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.send)(self.raw, data.as_ptr().cast(), data.len(), &mut n) })?;
        Ok(n)
    }
    pub fn recv(&mut self, buf: &mut [u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.recv)(self.raw, buf.as_mut_ptr().cast(), buf.len(), &mut n) })?;
        Ok(n)
    }
    /// Wartet bis zu `timeout_ns`; `Busy` = Zeit um.
    pub fn wait(&mut self, readable: bool, writable: bool, timeout_ns: u64) -> Result<Ready, Error> {
        let events = (if readable { sys::NHAL_TLS_READABLE } else { 0 }) | (if writable { sys::NHAL_TLS_WRITABLE } else { 0 });
        let mut r = 0u32;
        check(unsafe { (self.table.wait)(self.raw, events, timeout_ns, &mut r) })?;
        Ok(Ready { readable: r & sys::NHAL_TLS_READABLE != 0, writable: r & sys::NHAL_TLS_WRITABLE != 0 })
    }
    /// 12 oder 13 nach dem Handshake, sonst 0.
    pub fn version(&mut self) -> u32 {
        unsafe { (self.table.version)(self.raw) }
    }
}

impl Drop for TlsStream<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── fs.async_read ──────────────────────────────────────────────────────── */

pub struct FsAsyncRead;
impl Feature for FsAsyncRead {
    const NAME: &'static str = "fs.async_read";
    const VERSION: u32 = 2;
    type Table = sys::nhal_fs_async_read_v2;
}

/// Asynchrones Lesen aus fs.async_read; hier blockierend verpackt (einreichen, warten, abholen).
#[derive(Clone, Copy)]
pub struct Reader<'a> {
    table: &'a sys::nhal_fs_async_read_v2,
}

impl<'a> Reader<'a> {
    /// Liest bis zu `size` Bytes ab `offset`; kürzer, wenn die Datei vorher endet.
    pub fn read(&self, path: &str, offset: u64, size: usize) -> Result<Vec<u8>, Error> {
        let p = c_path(path)?;
        let mut buf = vec![0u8; size];
        let mut req: sys::nhal_fs_request = 0;
        check(unsafe {
            (self.table.submit)(p.as_ptr(), offset, size, buf.as_mut_ptr().cast(), None, std::ptr::null_mut(), &mut req)
        })?;
        let mut n = 0usize;
        loop {
            let s = unsafe { (self.table.result)(req, &mut n) };
            if s.code != sys::NHAL_ERR_BUSY {
                check(s)?;
                break;
            }
            unsafe { (self.table.wait)(req, sys::NHAL_FS_WAIT_FOREVER) };
        }
        buf.truncate(n);
        Ok(buf)
    }
    /// Zahl der Lese-Threads (Desktop 2, Web 0).
    pub fn io_threads(&self) -> u32 {
        unsafe { (self.table.io_threads)() }
    }
}

/* ── fs.nworld ──────────────────────────────────────────────────────────── */

pub struct FsNworld;
impl Feature for FsNworld {
    const NAME: &'static str = "fs.nworld";
    const VERSION: u32 = 1;
    type Table = sys::nhal_fs_nworld_v1;
}

/// Eintrag im Index einer .nworld-Datei.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WorldEntry {
    pub key: u64,
    pub offset: u64,
    pub size: u64,
    pub crc32c: u32,
    pub name: Option<String>,
}

fn world_entry(e: &sys::nhal_nworld_entry) -> WorldEntry {
    WorldEntry {
        key: e.key,
        offset: e.offset,
        size: e.size,
        crc32c: e.crc32c,
        name: if e.name.is_null() { None } else { Some(text(e.name)) },
    }
}

/// .nworld-Container: Lesen über fs.async_read, Schreiben über fs.file.
#[derive(Clone, Copy)]
pub struct Worlds<'a> {
    table: &'a sys::nhal_fs_nworld_v1,
    reader: &'a sys::nhal_fs_async_read_v2,
    files: Option<&'a sys::nhal_fs_file_v1>,
}

impl<'a> Worlds<'a> {
    /// Schlüssel zu einem Namen (FNV-1a, 64 Bit).
    pub fn key(&self, name: &str) -> u64 {
        match std::ffi::CString::new(name) {
            Ok(c) => unsafe { (self.table.key)(c.as_ptr()) },
            Err(_) => 0,
        }
    }
    /// CRC-32C über `data`.
    pub fn crc32c(&self, data: &[u8]) -> u32 {
        unsafe { (self.table.crc32c)(0, data.as_ptr().cast(), data.len()) }
    }
    /// Öffnen und warten, bis der Index geladen und geprüft ist.
    pub fn open(&self, path: &str) -> Result<World<'a>, Error> {
        let p = c_path(path)?;
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.open)(self.reader, p.as_ptr(), &mut raw) })?;
        let w = World { table: self.table, reader: self.reader, raw };
        loop {
            let s = unsafe { (self.table.status)(w.raw) };
            if s.code != sys::NHAL_ERR_BUSY {
                check(s)?;
                return Ok(w);
            }
            unsafe { (self.reader.drain)() };
        }
    }
    /// Neue Datei anlegen (vorhandene wird ersetzt); braucht fs.file.
    pub fn create(&self, path: &str) -> Result<WorldWriter<'a>, Error> {
        let files = self.files.ok_or_else(|| missing(FsFile::NAME, "fs.file (zum Schreiben)"))?;
        let p = c_path(path)?;
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.writer_create)(files, p.as_ptr(), &mut raw) })?;
        Ok(WorldWriter { table: self.table, raw })
    }
}

/// Geöffnete .nworld-Datei; `Drop` schließt sie.
pub struct World<'a> {
    table: &'a sys::nhal_fs_nworld_v1,
    reader: &'a sys::nhal_fs_async_read_v2,
    raw: *mut sys::nhal_nworld,
}

impl World<'_> {
    pub fn entries(&self) -> Vec<WorldEntry> {
        let n = unsafe { (self.table.count)(self.raw) };
        let mut v = Vec::with_capacity(n as usize);
        for i in 0..n {
            let mut e = sys::nhal_nworld_entry { key: 0, offset: 0, size: 0, crc32c: 0, name: std::ptr::null() };
            if unsafe { (self.table.entry_at)(self.raw, i, &mut e) }.code == sys::NHAL_OK {
                v.push(world_entry(&e));
            }
        }
        v
    }
    /// None, wenn es den Schlüssel nicht gibt.
    pub fn find(&self, key: u64) -> Option<WorldEntry> {
        let mut e = sys::nhal_nworld_entry { key: 0, offset: 0, size: 0, crc32c: 0, name: std::ptr::null() };
        (unsafe { (self.table.find)(self.raw, key, &mut e) }.code == sys::NHAL_OK).then(|| world_entry(&e))
    }
    /// Teil lesen und prüfen (`Code::Io` bei falscher Prüfsumme).
    pub fn read(&mut self, key: u64) -> Result<Vec<u8>, Error> {
        let size = self.find(key).map(|e| e.size as usize).unwrap_or(0);
        let mut buf = vec![0u8; size];
        let mut req: sys::nhal_fs_request = 0;
        check(unsafe { (self.table.read)(self.raw, key, buf.as_mut_ptr().cast(), buf.len(), &mut req) })?;
        let mut n = 0usize;
        loop {
            let s = unsafe { (self.table.result)(self.raw, req, &mut n) };
            if s.code != sys::NHAL_ERR_BUSY {
                check(s)?;
                break;
            }
            unsafe { (self.reader.wait)(req, sys::NHAL_FS_WAIT_FOREVER) };
        }
        buf.truncate(n);
        Ok(buf)
    }
}

impl Drop for World<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/// Schreiber für eine neue .nworld-Datei; ohne `finish` bleibt die Datei unfertig.
pub struct WorldWriter<'a> {
    table: &'a sys::nhal_fs_nworld_v1,
    raw: *mut sys::nhal_nworld_writer,
}

impl WorldWriter<'_> {
    /// Teil anhängen: mit Namen (Schlüssel = key(name)) oder eigenem Schlüssel ≠ 0.
    pub fn add(&mut self, name: Option<&str>, key: u64, data: &[u8]) -> Result<(), Error> {
        let n = name.map(c_path).transpose()?;
        check(unsafe {
            (self.table.writer_add)(self.raw, n.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()), key, data.as_ptr().cast(), data.len())
        })
    }
    /// Index und Kopf schreiben und schließen.
    pub fn finish(mut self) -> Result<(), Error> {
        let raw = std::mem::replace(&mut self.raw, std::ptr::null_mut());
        check(unsafe { (self.table.writer_finish)(raw) })
    }
}

impl Drop for WorldWriter<'_> {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { (self.table.writer_abort)(self.raw) };
        }
    }
}

/* ── text.truetype ──────────────────────────────────────────────────────── */

pub struct TextTruetype;
impl Feature for TextTruetype {
    const NAME: &'static str = "text.truetype";
    const VERSION: u32 = 1;
    type Table = sys::nhal_text_truetype_v1;
}

/// OpenType-Tag aus vier Zeichen, z. B. `tag(b"wght")`.
pub const fn tag(t: &[u8; 4]) -> u32 {
    (t[0] as u32) << 24 | (t[1] as u32) << 16 | (t[2] as u32) << 8 | t[3] as u32
}

pub type Metrics = sys::nhal_ttf_metrics;
pub type GlyphInfo = sys::nhal_ttf_glyph_info;
pub type Axis = sys::nhal_ttf_axis;

/// Schriften aus text.truetype; gültig, solange der Kontext lebt.
#[derive(Clone, Copy)]
pub struct Fonts<'a> {
    table: &'a sys::nhal_text_truetype_v1,
}

impl<'a> Fonts<'a> {
    /// Lädt .ttf/.otf/.ttc (die Daten werden kopiert).
    pub fn load(&self, data: &[u8]) -> Result<Font<'a>, Error> {
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.load)(data.as_ptr().cast(), data.len(), &mut raw) })?;
        Ok(Font { table: self.table, raw })
    }
}

/// Geladene Schrift; `Drop` gibt sie frei.
pub struct Font<'a> {
    table: &'a sys::nhal_text_truetype_v1,
    raw: *mut sys::nhal_ttf_font,
}

impl Font<'_> {
    fn has(&self, end: usize) -> bool {
        self.table.struct_size as usize >= end
    }
    pub fn scale_for_pixel_height(&self, px: f32) -> f32 {
        unsafe { (self.table.scale_for_pixel_height)(self.raw, px) }
    }
    pub fn metrics(&self, scale: f32) -> Metrics {
        let mut m = Metrics::default();
        unsafe { (self.table.metrics)(self.raw, scale, &mut m) };
        m
    }
    /// 0 = Zeichen fehlt.
    pub fn glyph_index(&self, c: char) -> u32 {
        unsafe { (self.table.glyph_index)(self.raw, c as u32) }
    }
    pub fn glyph_info(&self, glyph: u32, scale: f32) -> Result<GlyphInfo, Error> {
        let mut g = GlyphInfo::default();
        check(unsafe { (self.table.glyph_info)(self.raw, glyph, scale, &mut g) })?;
        Ok(g)
    }
    pub fn kerning(&self, left: u32, right: u32, scale: f32) -> f32 {
        unsafe { (self.table.kerning)(self.raw, left, right, scale) }
    }
    /// Abdeckung 0–255, Zeile für Zeile (Breite x1 − x0, Höhe y1 − y0 aus glyph_info).
    pub fn rasterize(&self, glyph: u32, scale: f32) -> Result<(GlyphInfo, Vec<u8>), Error> {
        let g = self.glyph_info(glyph, scale)?;
        let (w, h) = ((g.x1 - g.x0).max(0) as u32, (g.y1 - g.y0).max(0) as u32);
        let mut px = vec![0u8; (w * h) as usize];
        check(unsafe { (self.table.rasterize)(self.raw, glyph, scale, px.as_mut_ptr(), w, h, w) })?;
        Ok((g, px))
    }
    /// Glyphen und Cluster (Index des Zeichens in `text`, in Zeichen gezählt) nach GSUB.
    pub fn shape(&self, text: &str) -> Result<Vec<(u32, u32)>, Error> {
        if !self.has(std::mem::offset_of!(sys::nhal_text_truetype_v1, shape) + std::mem::size_of::<usize>()) {
            return Err(missing(TextTruetype::NAME, "shape"));
        }
        let cps: Vec<u32> = text.chars().map(|c| c as u32).collect();
        let mut cap = cps.len() * 2 + 8;
        loop {
            let (mut g, mut c, mut n) = (vec![0u32; cap], vec![0u32; cap], 0u32);
            let s = unsafe {
                (self.table.shape)(self.raw, cps.as_ptr(), cps.len() as u32, std::ptr::null(), g.as_mut_ptr(), c.as_mut_ptr(), cap as u32, &mut n)
            };
            if s.code == sys::NHAL_ERR_OUT_OF_MEMORY && cap < cps.len() * 64 + 64 {
                cap *= 4;
                continue;
            }
            check(s)?;
            g.truncate(n as usize);
            c.truncate(n as usize);
            return Ok(g.into_iter().zip(c).collect());
        }
    }
    /// Achsen aus fvar (leer bei festen Schriften).
    pub fn axes(&self) -> Vec<Axis> {
        if !self.has(std::mem::offset_of!(sys::nhal_text_truetype_v1, axes) + std::mem::size_of::<usize>()) {
            return Vec::new();
        }
        let n = unsafe { (self.table.axes)(self.raw, std::ptr::null_mut(), 0) };
        let mut v = vec![Axis::default(); n as usize];
        unsafe { (self.table.axes)(self.raw, v.as_mut_ptr(), n) };
        v
    }
    /// Achsenwerte in Nutzer-Einheiten, z. B. `&[(tag(b"wght"), 700.0)]`; leer = Standard.
    pub fn set_variation(&mut self, values: &[(u32, f32)]) -> Result<(), Error> {
        if !self.has(std::mem::offset_of!(sys::nhal_text_truetype_v1, set_variation) + std::mem::size_of::<usize>()) {
            return Err(missing(TextTruetype::NAME, "set_variation"));
        }
        let v: Vec<sys::nhal_ttf_variation> = values.iter().map(|&(tag, value)| sys::nhal_ttf_variation { tag, value }).collect();
        check(unsafe { (self.table.set_variation)(self.raw, v.as_ptr(), v.len() as u32) })
    }
}

impl Drop for Font<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.destroy)(self.raw) };
    }
}

impl Context {
    /// Asynchrones Lesen aus fs.async_read (blockierend verpackt), falls aktiv.
    pub fn reader(&self) -> Option<Reader<'_>> {
        self.table::<FsAsyncRead>().map(|t| Reader { table: t })
    }
    /// .nworld-Container, falls fs.nworld und fs.async_read aktiv sind (Schreiben zusätzlich mit fs.file).
    pub fn worlds(&self) -> Option<Worlds<'_>> {
        let table = self.table::<FsNworld>()?;
        let reader = self.table::<FsAsyncRead>()?;
        Some(Worlds { table, reader, files: self.table::<FsFile>() })
    }
    /// Schriften aus text.truetype, falls aktiv.
    pub fn fonts(&self) -> Option<Fonts<'_>> {
        self.table::<TextTruetype>().map(|t| Fonts { table: t })
    }
}

impl Context {
    /// Dateien aus fs.file, falls aktiv.
    pub fn files(&self) -> Option<Files<'_>> {
        self.table::<FsFile>().map(|t| Files { table: t })
    }
    /// Tensor-Rechenarten aus compute.tensor_basic, falls aktiv.
    pub fn tensors(&self) -> Option<Tensors<'_>> {
        self.table::<TensorBasic>().map(|t| Tensors { table: t })
    }
    /// TLS-Client aus net.tls, falls aktiv.
    pub fn tls(&self) -> Option<Tls<'_>> {
        self.table::<NetTls>().map(|t| Tls { table: t })
    }
}

/* ── net.resolve, net.socket_tcp ────────────────────────────────────────── */

/// Adressfamilie.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Family {
    V4,
    V6,
}

/// Netzadresse wie `nhal_net_address`: IPv4 in den ersten 4 Bytes, Port in Host-Reihenfolge.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Address {
    pub family: Family,
    pub bytes: [u8; 16],
    pub port: u16,
}

impl Address {
    /// IPv4-Adresse aus vier Bytes.
    pub fn v4(a: [u8; 4], port: u16) -> Address {
        let mut bytes = [0u8; 16];
        bytes[..4].copy_from_slice(&a);
        Address { family: Family::V4, bytes, port }
    }
    fn to_raw(self) -> sys::nhal_net_address {
        let family = if self.family == Family::V4 { sys::NHAL_NET_IPV4 } else { sys::NHAL_NET_IPV6 };
        sys::nhal_net_address { family, bytes: self.bytes, port: self.port }
    }
    fn from_raw(r: &sys::nhal_net_address) -> Address {
        let family = if r.family == sys::NHAL_NET_IPV6 { Family::V6 } else { Family::V4 };
        Address { family, bytes: r.bytes, port: r.port }
    }
}

fn empty_address() -> sys::nhal_net_address {
    sys::nhal_net_address { family: 0, bytes: [0; 16], port: 0 }
}

pub struct NetResolve;
impl Feature for NetResolve {
    const NAME: &'static str = "net.resolve";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_resolve_v1;
}

/// Namensauflösung aus net.resolve; blockiert, bis das System antwortet.
#[derive(Clone, Copy)]
pub struct Resolver<'a> {
    table: &'a sys::nhal_net_resolve_v1,
}

impl Resolver<'_> {
    /// Adressen für `host` mit `port`; `family` None = beide Familien.
    pub fn resolve(&self, host: &str, port: u16, family: Option<Family>) -> Result<Vec<Address>, Error> {
        let h = c_path(host)?;
        let fam = match family {
            None => 0u32,
            Some(Family::V4) => sys::NHAL_NET_IPV4 as u32,
            Some(Family::V6) => sys::NHAL_NET_IPV6 as u32,
        };
        let mut out = [empty_address(); 32];
        let mut count = 0u32;
        check(unsafe { (self.table.resolve)(h.as_ptr(), port, fam, out.as_mut_ptr(), out.len() as u32, &mut count) })?;
        Ok(out[..(count as usize).min(out.len())].iter().map(Address::from_raw).collect())
    }
}

pub struct NetTcp;
impl Feature for NetTcp {
    const NAME: &'static str = "net.socket_tcp";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_socket_tcp_v1;
}

/// TCP aus net.socket_tcp; alles nicht blockierend, `Code::Busy` = gerade nicht.
#[derive(Clone, Copy)]
pub struct Tcp<'a> {
    table: &'a sys::nhal_net_socket_tcp_v1,
}

impl<'a> Tcp<'a> {
    /// Adresse aus Text (IPv4, IPv6 in eckigen Klammern, jeweils mit oder ohne Port).
    pub fn parse(&self, text: &str) -> Result<Address, Error> {
        let t = c_path(text)?;
        let mut a = empty_address();
        check(unsafe { (self.table.parse_address)(t.as_ptr(), &mut a) })?;
        Ok(Address::from_raw(&a))
    }
    pub fn format(&self, address: &Address) -> String {
        let raw = address.to_raw();
        let mut buf = [0 as c_char; sys::NHAL_NET_ADDRESS_TEXT_MAX];
        unsafe { (self.table.format_address)(&raw, buf.as_mut_ptr(), buf.len()) };
        text(buf.as_ptr())
    }
    /// Server; Port 0 = vom System gewählt (`local_address` verrät ihn).
    pub fn listen(&self, bind: &Address, backlog: u32) -> Result<TcpSocket<'a>, Error> {
        let raw = bind.to_raw();
        let mut s = std::ptr::null_mut();
        check(unsafe { (self.table.listen)(&raw, backlog, &mut s) })?;
        Ok(TcpSocket { table: self.table, raw: s })
    }
    /// Verbindung anstoßen; `TcpSocket::connected` sagt, wie weit der Aufbau ist.
    pub fn connect(&self, to: &Address) -> Result<TcpSocket<'a>, Error> {
        let raw = to.to_raw();
        let mut s = std::ptr::null_mut();
        check(unsafe { (self.table.connect)(&raw, &mut s) })?;
        Ok(TcpSocket { table: self.table, raw: s })
    }
}

/// Offener TCP-Socket (Server oder Verbindung); `Drop` schließt ihn.
pub struct TcpSocket<'a> {
    table: &'a sys::nhal_net_socket_tcp_v1,
    raw: *mut sys::nhal_tcp_socket,
}

impl<'a> TcpSocket<'a> {
    /// Wartende Verbindung annehmen; `Busy` = niemand wartet.
    pub fn accept(&mut self) -> Result<(TcpSocket<'a>, Address), Error> {
        let mut s = std::ptr::null_mut();
        let mut peer = empty_address();
        check(unsafe { (self.table.accept)(self.raw, &mut s, &mut peer) })?;
        Ok((TcpSocket { table: self.table, raw: s }, Address::from_raw(&peer)))
    }
    /// Ok = verbunden, `Busy` = im Aufbau, `Unavailable` = abgelehnt.
    pub fn connected(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.connected)(self.raw) })
    }
    pub fn send(&mut self, data: &[u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.send)(self.raw, data.as_ptr().cast(), data.len(), &mut n) })?;
        Ok(n)
    }
    /// `Unavailable` = Gegenstelle hat geschlossen und alles ist gelesen.
    pub fn recv(&mut self, buf: &mut [u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.recv)(self.raw, buf.as_mut_ptr().cast(), buf.len(), &mut n) })?;
        Ok(n)
    }
    pub fn shutdown_send(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.shutdown_send)(self.raw) })
    }
    /// Wartet bis zu `timeout_ns`; `Busy` = Zeit um.
    pub fn wait(&mut self, readable: bool, writable: bool, timeout_ns: u64) -> Result<Ready, Error> {
        let events = (if readable { sys::NHAL_TCP_READABLE } else { 0 }) | (if writable { sys::NHAL_TCP_WRITABLE } else { 0 });
        let mut r = 0u32;
        check(unsafe { (self.table.wait)(self.raw, events, timeout_ns, &mut r) })?;
        Ok(Ready { readable: r & sys::NHAL_TCP_READABLE != 0, writable: r & sys::NHAL_TCP_WRITABLE != 0 })
    }
    pub fn local_address(&mut self) -> Result<Address, Error> {
        let mut a = empty_address();
        check(unsafe { (self.table.local_address)(self.raw, &mut a) })?;
        Ok(Address::from_raw(&a))
    }
    pub fn peer_address(&mut self) -> Result<Address, Error> {
        let mut a = empty_address();
        check(unsafe { (self.table.peer_address)(self.raw, &mut a) })?;
        Ok(Address::from_raw(&a))
    }
    pub fn set_nodelay(&mut self, on: bool) -> Result<(), Error> {
        check(unsafe { (self.table.set_nodelay)(self.raw, on) })
    }
}

impl Drop for TcpSocket<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── sys.shell ──────────────────────────────────────────────────────────── */

pub struct SysShell;
impl Feature for SysShell {
    const NAME: &'static str = "sys.shell";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_shell_v1;
}

/// Ordner der App und "im System öffnen" aus sys.shell.
#[derive(Clone, Copy)]
pub struct Shell<'a> {
    table: &'a sys::nhal_sys_shell_v1,
}

fn dir_from(f: impl FnOnce(*mut c_char, usize) -> sys::nhal_status) -> Result<String, Error> {
    let mut buf = vec![0 as c_char; 4096];
    check(f(buf.as_mut_ptr(), buf.len()))?;
    Ok(text(buf.as_ptr()))
}

impl Shell<'_> {
    pub fn program_dir(&self) -> Result<String, Error> {
        dir_from(|b, n| unsafe { (self.table.program_dir)(b, n) })
    }
    pub fn resource_dir(&self) -> Result<String, Error> {
        dir_from(|b, n| unsafe { (self.table.resource_dir)(b, n) })
    }
    /// Ordner für Spielstände und Einstellungen; wird bei Bedarf angelegt.
    pub fn user_data_dir(&self, app_name: &str) -> Result<String, Error> {
        let a = c_path(app_name)?;
        dir_from(|b, n| unsafe { (self.table.user_data_dir)(a.as_ptr(), b, n) })
    }
    /// URL oder vorhandene Datei mit dem Standardprogramm öffnen; kehrt sofort zurück.
    pub fn open(&self, url_or_path: &str) -> Result<(), Error> {
        let u = c_path(url_or_path)?;
        check(unsafe { (self.table.open)(u.as_ptr()) })
    }
}

impl Context {
    /// Namensauflösung aus net.resolve, falls aktiv.
    pub fn resolver(&self) -> Option<Resolver<'_>> {
        self.table::<NetResolve>().map(|t| Resolver { table: t })
    }
    /// TCP aus net.socket_tcp, falls aktiv.
    pub fn tcp(&self) -> Option<Tcp<'_>> {
        self.table::<NetTcp>().map(|t| Tcp { table: t })
    }
    /// Ordner der App aus sys.shell, falls aktiv.
    pub fn shell(&self) -> Option<Shell<'_>> {
        self.table::<SysShell>().map(|t| Shell { table: t })
    }
}

/* ── net.socket_udp ─────────────────────────────────────────────────────── */

pub struct NetUdp;
impl Feature for NetUdp {
    const NAME: &'static str = "net.socket_udp";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_socket_udp_v1;
}

/// UDP aus net.socket_udp; nicht blockierend, `Code::Busy` = gerade nichts da.
#[derive(Clone, Copy)]
pub struct Udp<'a> {
    table: &'a sys::nhal_net_socket_udp_v1,
}

/// Empfangenes Datagramm.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Datagram {
    pub data: Vec<u8>,
    pub truncated: bool,
    pub from: Address,
}

impl<'a> Udp<'a> {
    pub fn parse(&self, text: &str) -> Result<Address, Error> {
        let t = c_path(text)?;
        let mut a = empty_address();
        check(unsafe { (self.table.parse_address)(t.as_ptr(), &mut a) })?;
        Ok(Address::from_raw(&a))
    }
    pub fn format(&self, address: &Address) -> String {
        let raw = address.to_raw();
        let mut buf = [0 as c_char; sys::NHAL_NET_ADDRESS_TEXT_MAX];
        unsafe { (self.table.format_address)(&raw, buf.as_mut_ptr(), buf.len()) };
        text(buf.as_ptr())
    }
    /// Socket an `bind`; Port 0 = vom System gewählt.
    pub fn open(&self, bind: &Address) -> Result<UdpSocket<'a>, Error> {
        let raw = bind.to_raw();
        let mut s = std::ptr::null_mut();
        check(unsafe { (self.table.open)(&raw, &mut s) })?;
        Ok(UdpSocket { table: self.table, raw: s })
    }
}

/// Offener UDP-Socket; `Drop` schließt ihn.
pub struct UdpSocket<'a> {
    table: &'a sys::nhal_net_socket_udp_v1,
    raw: *mut sys::nhal_udp_socket,
}

impl UdpSocket<'_> {
    pub fn local_address(&mut self) -> Result<Address, Error> {
        let mut a = empty_address();
        check(unsafe { (self.table.local_address)(self.raw, &mut a) })?;
        Ok(Address::from_raw(&a))
    }
    pub fn send_to(&mut self, to: &Address, data: &[u8]) -> Result<(), Error> {
        let raw = to.to_raw();
        check(unsafe { (self.table.send_to)(self.raw, &raw, data.as_ptr().cast(), data.len()) })
    }
    /// Nächstes Datagramm (höchstens `capacity` Bytes); `None` = gerade keins da.
    pub fn recv_from(&mut self, capacity: usize) -> Result<Option<Datagram>, Error> {
        let mut buf = vec![0u8; capacity];
        let mut d = sys::nhal_udp_datagram { received: false, truncated: false, size: 0, from: empty_address() };
        check(unsafe { (self.table.recv_from)(self.raw, buf.as_mut_ptr().cast(), buf.len(), &mut d) })?;
        if !d.received {
            return Ok(None);
        }
        buf.truncate(d.size.min(capacity));
        Ok(Some(Datagram { data: buf, truncated: d.truncated, from: Address::from_raw(&d.from) }))
    }
    /// Wartet bis zu `timeout_ms` (0 = nur nachsehen); true = Daten da.
    pub fn wait(&mut self, timeout_ms: u32) -> Result<bool, Error> {
        let mut r = false;
        check(unsafe { (self.table.wait)(self.raw, timeout_ms, &mut r) })?;
        Ok(r)
    }
}

impl Drop for UdpSocket<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── fs.async_write ─────────────────────────────────────────────────────── */

pub struct FsAsyncWrite;
impl Feature for FsAsyncWrite {
    const NAME: &'static str = "fs.async_write";
    const VERSION: u32 = 1;
    type Table = sys::nhal_fs_async_write_v1;
}

/// Asynchrones Schreiben aus fs.async_write; hier blockierend verpackt (einreichen, warten, abholen).
#[derive(Clone, Copy)]
pub struct Writer<'a> {
    table: &'a sys::nhal_fs_async_write_v1,
}

impl Writer<'_> {
    /// Schreibt `data` ab `offset`; `create` legt die Datei an, `truncate` kürzt sie vorher.
    pub fn write(&self, path: &str, offset: u64, data: &[u8], create: bool, truncate: bool) -> Result<usize, Error> {
        let p = c_path(path)?;
        let flags = (if create { sys::NHAL_WRITE_CREATE } else { 0 }) | (if truncate { sys::NHAL_WRITE_TRUNCATE } else { 0 });
        let mut req: sys::nhal_fs_request = 0;
        check(unsafe {
            (self.table.submit)(p.as_ptr(), offset, data.as_ptr().cast(), data.len(), flags, None, std::ptr::null_mut(), &mut req)
        })?;
        let mut n = 0usize;
        loop {
            let s = unsafe { (self.table.result)(req, &mut n) };
            if s.code != sys::NHAL_ERR_BUSY {
                check(s)?;
                break;
            }
            unsafe { (self.table.wait)(req, sys::NHAL_FS_WAIT_FOREVER) };
        }
        Ok(n)
    }
    /// Zahl der Schreib-Threads.
    pub fn io_threads(&self) -> u32 {
        unsafe { (self.table.io_threads)() }
    }
}

impl Context {
    /// UDP aus net.socket_udp, falls aktiv.
    pub fn udp(&self) -> Option<Udp<'_>> {
        self.table::<NetUdp>().map(|t| Udp { table: t })
    }
    /// Asynchrones Schreiben aus fs.async_write (blockierend verpackt), falls aktiv.
    pub fn writer(&self) -> Option<Writer<'_>> {
        self.table::<FsAsyncWrite>().map(|t| Writer { table: t })
    }
}

/* ── audio.decode ───────────────────────────────────────────────────────── */

pub struct AudioDecode;
impl Feature for AudioDecode {
    const NAME: &'static str = "audio.decode";
    const VERSION: u32 = 1;
    type Table = sys::nhal_audio_decode_v1;
}

/// Containerformat einer Audiodatei.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Container {
    Unknown,
    Wav,
    Ogg,
    Mp3,
    Flac,
}

/// Was in einer Audiodatei steckt.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AudioInfo {
    pub container: Container,
    pub sample_rate: u32,
    pub channels: u32,
    pub bits_per_sample: u32,
    pub is_float: bool,
    pub frames: u64,
}

impl AudioInfo {
    fn from_raw(r: &sys::nhal_audio_file_info) -> AudioInfo {
        let container = match r.container {
            1 => Container::Wav,
            2 => Container::Ogg,
            3 => Container::Mp3,
            4 => Container::Flac,
            _ => Container::Unknown,
        };
        AudioInfo {
            container,
            sample_rate: r.sample_rate,
            channels: r.channels,
            bits_per_sample: r.bits_per_sample,
            is_float: r.is_float,
            frames: r.frames,
        }
    }
}

fn empty_audio_info() -> sys::nhal_audio_file_info {
    sys::nhal_audio_file_info { container: 0, sample_rate: 0, channels: 0, bits_per_sample: 0, is_float: false, frames: 0 }
}

/// WAV, FLAC, MP3 und Ogg Vorbis aus dem Speicher zu float-PCM (Kanäle verschränkt).
#[derive(Clone, Copy)]
pub struct Decoder<'a> {
    table: &'a sys::nhal_audio_decode_v1,
}

impl<'a> Decoder<'a> {
    pub fn probe(&self, data: &[u8]) -> Result<AudioInfo, Error> {
        let mut i = empty_audio_info();
        check(unsafe { (self.table.probe)(data.as_ptr().cast(), data.len(), &mut i) })?;
        Ok(AudioInfo::from_raw(&i))
    }
    /// Ganze Datei dekodieren; Samples verschränkt (frames × channels).
    pub fn decode(&self, data: &[u8]) -> Result<(AudioInfo, Vec<f32>), Error> {
        let info = self.probe(data)?;
        let channels = info.channels.max(1) as usize;
        let mut pcm = vec![0f32; info.frames as usize * channels];
        let mut i = empty_audio_info();
        let mut written = 0u64;
        check(unsafe {
            (self.table.decode)(data.as_ptr().cast(), data.len(), pcm.as_mut_ptr(), info.frames, &mut i, &mut written)
        })?;
        pcm.truncate(written as usize * channels);
        Ok((AudioInfo::from_raw(&i), pcm))
    }
    /// Strom über `data` (die Bytes müssen so lange leben wie der Strom).
    pub fn stream<'d>(&self, data: &'d [u8]) -> Result<AudioStream<'a, 'd>, Error> {
        let end = std::mem::offset_of!(sys::nhal_audio_decode_v1, stream_close) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing(AudioDecode::NAME, "stream_open"));
        }
        let mut i = empty_audio_info();
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.stream_open)(data.as_ptr().cast(), data.len(), &mut i, &mut raw) })?;
        Ok(AudioStream { table: self.table, raw, info: AudioInfo::from_raw(&i), _data: PhantomData })
    }
}

/// Dekodierstrom; `Drop` schließt ihn.
pub struct AudioStream<'a, 'd> {
    table: &'a sys::nhal_audio_decode_v1,
    raw: *mut sys::nhal_audio_stream,
    info: AudioInfo,
    _data: PhantomData<&'d [u8]>,
}

impl AudioStream<'_, '_> {
    pub fn info(&self) -> AudioInfo {
        self.info
    }
    /// Bis zu `max_frames` Frames; leer = Ende.
    pub fn read(&mut self, max_frames: usize) -> Result<Vec<f32>, Error> {
        let channels = self.info.channels.max(1) as usize;
        let mut pcm = vec![0f32; max_frames * channels];
        let mut written = 0u64;
        check(unsafe { (self.table.stream_read)(self.raw, pcm.as_mut_ptr(), max_frames as u64, &mut written) })?;
        pcm.truncate(written as usize * channels);
        Ok(pcm)
    }
    /// Auf einen Frame springen (hinter dem Ende: Ende).
    pub fn seek(&mut self, frame: u64) -> Result<(), Error> {
        check(unsafe { (self.table.stream_seek)(self.raw, frame) })
    }
    /// Nächster Frame.
    pub fn tell(&self) -> u64 {
        unsafe { (self.table.stream_tell)(self.raw) }
    }
}

impl Drop for AudioStream<'_, '_> {
    fn drop(&mut self) {
        unsafe { (self.table.stream_close)(self.raw) };
    }
}

impl Context {
    /// Audiodateien dekodieren aus audio.decode, falls aktiv.
    pub fn decoder(&self) -> Option<Decoder<'_>> {
        self.table::<AudioDecode>().map(|t| Decoder { table: t })
    }
}

/* ── ipc.local_socket ───────────────────────────────────────────────────── */

pub struct IpcLocal;
impl Feature for IpcLocal {
    const NAME: &'static str = "ipc.local_socket";
    const VERSION: u32 = 1;
    type Table = sys::nhal_ipc_local_socket_v1;
}

/// Lokale Verbindungen zwischen Prozessen über einen Namen (1–64 Zeichen aus A–Z, a–z, 0–9, '.', '_', '-').
#[derive(Clone, Copy)]
pub struct Ipc<'a> {
    table: &'a sys::nhal_ipc_local_socket_v1,
}

impl<'a> Ipc<'a> {
    /// Server unter `name`; `Code::Busy` = dort lauscht schon einer.
    pub fn listen(&self, name: &str) -> Result<IpcSocket<'a>, Error> {
        let n = c_path(name)?;
        let mut s = std::ptr::null_mut();
        check(unsafe { (self.table.listen)(n.as_ptr(), &mut s) })?;
        Ok(IpcSocket { table: self.table, raw: s })
    }
    /// Verbinden; `Code::NotFound` = niemand lauscht unter dem Namen.
    pub fn connect(&self, name: &str) -> Result<IpcSocket<'a>, Error> {
        let n = c_path(name)?;
        let mut s = std::ptr::null_mut();
        check(unsafe { (self.table.connect)(n.as_ptr(), &mut s) })?;
        Ok(IpcSocket { table: self.table, raw: s })
    }
}

/// Server oder Verbindung; nicht blockierend (`Code::Busy` = gerade nicht). `Drop` schließt.
pub struct IpcSocket<'a> {
    table: &'a sys::nhal_ipc_local_socket_v1,
    raw: *mut sys::nhal_ipc_socket,
}

impl<'a> IpcSocket<'a> {
    pub fn accept(&mut self) -> Result<IpcSocket<'a>, Error> {
        let mut c = std::ptr::null_mut();
        check(unsafe { (self.table.accept)(self.raw, &mut c) })?;
        Ok(IpcSocket { table: self.table, raw: c })
    }
    pub fn send(&mut self, data: &[u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.send)(self.raw, data.as_ptr().cast(), data.len(), &mut n) })?;
        Ok(n)
    }
    /// `Code::Unavailable` = Gegenstelle hat geschlossen und alles ist gelesen.
    pub fn recv(&mut self, buffer: &mut [u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.recv)(self.raw, buffer.as_mut_ptr().cast(), buffer.len(), &mut n) })?;
        Ok(n)
    }
    /// Wartet bis zu `timeout_ns`; `Code::Busy` = Zeit um.
    pub fn wait(&mut self, readable: bool, writable: bool, timeout_ns: u64) -> Result<Ready, Error> {
        let ev = (if readable { sys::NHAL_IPC_READABLE } else { 0 }) | (if writable { sys::NHAL_IPC_WRITABLE } else { 0 });
        let mut r = 0u32;
        check(unsafe { (self.table.wait)(self.raw, ev, timeout_ns, &mut r) })?;
        Ok(Ready { readable: r & sys::NHAL_IPC_READABLE != 0, writable: r & sys::NHAL_IPC_WRITABLE != 0 })
    }
}

impl Drop for IpcSocket<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── proc.spawn ─────────────────────────────────────────────────────────── */

pub struct ProcSpawn;
impl Feature for ProcSpawn {
    const NAME: &'static str = "proc.spawn";
    const VERSION: u32 = 1;
    type Table = sys::nhal_proc_spawn_v1;
}

/// Optionen für `Processes::spawn` (Bits wie NHAL_PROC_*).
pub mod proc_flags {
    /// `Process::write`, `Process::close_stdin`; sonst ist die Eingabe leer.
    pub const PIPE_STDIN: u32 = 1 << 0;
    /// `Process::read(Stream::Stdout)`; sonst erbt das Programm die Ausgabe.
    pub const PIPE_STDOUT: u32 = 1 << 1;
    /// `Process::read(Stream::Stderr)`.
    pub const PIPE_STDERR: u32 = 1 << 2;
    /// stderr dorthin, wohin stdout geht.
    pub const MERGE_STDERR: u32 = 1 << 3;
    /// Programm ohne Pfad im PATH suchen.
    pub const SEARCH_PATH: u32 = 1 << 4;
    /// Läuft nach `drop` und dem Ende der App weiter.
    pub const KEEP_RUNNING: u32 = 1 << 5;
    /// In einem Pseudo-Terminal (`Processes::has_pty`); Ein- und Ausgabe über `write`/`read(Stream::Stdout)`.
    pub const PTY: u32 = 1 << 6;
}

/// Was `Processes::spawn` außer Programm und Argumenten braucht.
#[derive(Clone, Copy, Debug, Default)]
pub struct SpawnOptions<'s> {
    /// Arbeitsordner; `None` = der der App.
    pub cwd: Option<&'s str>,
    /// "NAME=WERT" setzt, "NAME" entfernt; `None` = Umgebung der App erben.
    pub env: Option<&'s [&'s str]>,
    /// `proc_flags::*`
    pub flags: u32,
    /// Ausgabe an diese Datei anhängen.
    pub stdout_file: Option<&'s str>,
    pub stderr_file: Option<&'s str>,
    /// Mit `proc_flags::PTY`: Breite und Höhe in Zeichen, 0 = 80 × 24.
    pub pty_cols: u16,
    pub pty_rows: u16,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stream {
    Stdout,
    Stderr,
}

/// Was `Process::wait` meldet.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ProcReady {
    pub stdout: bool,
    pub stderr: bool,
    pub exited: bool,
}

/// Ende eines Programms: Exit-Code oder (macOS/Linux) das Signal, an dem es starb.
pub type ExitStatus = sys::nhal_proc_exit;

/// Andere Programme starten und beaufsichtigen (proc.spawn); gültig, solange der Kontext lebt.
#[derive(Clone, Copy)]
pub struct Processes<'a> {
    table: &'a sys::nhal_proc_spawn_v1,
}

fn c_list(items: &[&str]) -> Result<(Vec<std::ffi::CString>, Vec<*const c_char>), Error> {
    let owned = items.iter().map(|a| c_path(a)).collect::<Result<Vec<_>, _>>()?;
    let mut ptrs: Vec<*const c_char> = owned.iter().map(|c| c.as_ptr()).collect();
    ptrs.push(std::ptr::null());
    Ok((owned, ptrs))
}

impl<'a> Processes<'a> {
    /// Kann das Backend Pseudo-Terminals (`proc_flags::PTY`, `Process::resize`)?
    pub fn has_pty(&self) -> bool {
        let end = std::mem::offset_of!(sys::nhal_proc_spawn_v1, resize) + std::mem::size_of::<usize>();
        self.table.struct_size as usize >= end
    }

    /// Startet `program` mit `args` (ohne Shell). `Code::NotFound` = Programm oder Arbeitsordner fehlt.
    pub fn spawn(&self, program: &str, args: &[&str], options: &SpawnOptions<'_>) -> Result<Process<'a>, Error> {
        let prog = c_path(program)?;
        let (_args, arg_ptrs) = c_list(args)?;
        let cwd = options.cwd.map(c_path).transpose()?;
        let env = options.env.map(c_list).transpose()?;
        let out_file = options.stdout_file.map(c_path).transpose()?;
        let err_file = options.stderr_file.map(c_path).transpose()?;
        let opt = |c: &Option<std::ffi::CString>| c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr());
        let desc = sys::nhal_proc_desc {
            struct_size: std::mem::size_of::<sys::nhal_proc_desc>() as u32,
            program: prog.as_ptr(),
            args: arg_ptrs.as_ptr(),
            cwd: opt(&cwd),
            env: env.as_ref().map_or(std::ptr::null(), |(_, p)| p.as_ptr()),
            flags: options.flags,
            stdout_file: opt(&out_file),
            stderr_file: opt(&err_file),
            pty_cols: options.pty_cols,
            pty_rows: options.pty_rows,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.spawn)(&desc, &mut raw) })?;
        Ok(Process { table: self.table, raw })
    }
}

/// Ein gestartetes Programm. `drop` beendet es hart, außer mit `proc_flags::KEEP_RUNNING`.
pub struct Process<'a> {
    table: &'a sys::nhal_proc_spawn_v1,
    raw: *mut sys::nhal_proc,
}

impl Process<'_> {
    pub fn pid(&self) -> u64 {
        unsafe { (self.table.pid)(self.raw) }
    }
    /// Nicht blockierend; `Code::Busy` = Leitung voll, `Code::Unavailable` = liest nicht mehr.
    pub fn write(&mut self, data: &[u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.write)(self.raw, data.as_ptr().cast(), data.len(), &mut n) })?;
        Ok(n)
    }
    pub fn close_stdin(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.close_stdin)(self.raw) })
    }
    /// Nicht blockierend; `Code::Busy` = gerade nichts da, `Code::Unavailable` = zu und leer.
    pub fn read(&mut self, stream: Stream, buffer: &mut [u8]) -> Result<usize, Error> {
        let s = if stream == Stream::Stdout { sys::NHAL_PROC_STDOUT } else { sys::NHAL_PROC_STDERR };
        let mut n = 0usize;
        check(unsafe { (self.table.read)(self.raw, s, buffer.as_mut_ptr().cast(), buffer.len(), &mut n) })?;
        Ok(n)
    }
    /// Wartet bis zu `timeout_ns` auf das Gewählte; `Code::Busy` = Zeit um.
    pub fn wait(&mut self, stdout: bool, stderr: bool, exited: bool, timeout_ns: u64) -> Result<ProcReady, Error> {
        let ev = (if stdout { sys::NHAL_PROC_READABLE_STDOUT } else { 0 })
            | (if stderr { sys::NHAL_PROC_READABLE_STDERR } else { 0 })
            | (if exited { sys::NHAL_PROC_EXITED } else { 0 });
        let mut r = 0u32;
        check(unsafe { (self.table.wait)(self.raw, ev, timeout_ns, &mut r) })?;
        Ok(ProcReady {
            stdout: r & sys::NHAL_PROC_READABLE_STDOUT != 0,
            stderr: r & sys::NHAL_PROC_READABLE_STDERR != 0,
            exited: r & sys::NHAL_PROC_EXITED != 0,
        })
    }
    /// `None` = läuft noch.
    pub fn status(&mut self) -> Result<Option<ExitStatus>, Error> {
        let mut e = ExitStatus::default();
        match check(unsafe { (self.table.status)(self.raw, &mut e) }) {
            Ok(()) => Ok(Some(e)),
            Err(err) if err.code == Code::Busy => Ok(None),
            Err(err) => Err(err),
        }
    }
    /// Größe des Pseudo-Terminals ändern (nur mit `proc_flags::PTY`).
    pub fn resize(&mut self, cols: u16, rows: u16) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_proc_spawn_v1, resize) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing(ProcSpawn::NAME, "resize"));
        }
        check(unsafe { (self.table.resize)(self.raw, cols, rows) })
    }
    /// Ganze Gruppe beenden; `force` = hart. Windows ohne Fenster: höflich gibt `Code::Unsupported`.
    pub fn terminate(&mut self, force: bool) -> Result<(), Error> {
        check(unsafe { (self.table.terminate)(self.raw, force) })
    }
    /// Liest eine Leitung bis zum Ende (blockiert dafür, höchstens `timeout_ns`).
    pub fn read_to_end(&mut self, stream: Stream, timeout_ns: u64) -> Result<Vec<u8>, Error> {
        let (mut out, mut buf) = (Vec::new(), [0u8; 4096]);
        let start = std::time::Instant::now();
        loop {
            match self.read(stream, &mut buf) {
                Ok(n) => out.extend_from_slice(&buf[..n]),
                Err(e) if e.code == Code::Unavailable => return Ok(out),
                Err(e) if e.code == Code::Busy => {
                    let spent = start.elapsed().as_nanos() as u64;
                    if spent >= timeout_ns {
                        return Err(e);
                    }
                    let left = (timeout_ns - spent).min(100_000_000);
                    let _ = self.wait(stream == Stream::Stdout, stream == Stream::Stderr, false, left);
                }
                Err(e) => return Err(e),
            }
        }
    }
}

impl Drop for Process<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── net.websocket ──────────────────────────────────────────────────────── */

pub struct NetWebSocket;
impl Feature for NetWebSocket {
    const NAME: &'static str = "net.websocket";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_websocket_v1;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WsState {
    Connecting,
    Open,
    Closing,
    Closed,
}

/// Empfangene WebSocket-Nachricht.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WsMessage {
    pub data: Vec<u8>,
    pub text: bool,
    pub truncated: bool,
}

/// WebSocket-Client (ws:// und wss://).
#[derive(Clone, Copy)]
pub struct WebSockets<'a> {
    table: &'a sys::nhal_net_websocket_v1,
}

impl<'a> WebSockets<'a> {
    /// Verbindung anstoßen; `WebSocket::state` sagt, wie weit der Aufbau ist.
    pub fn connect(&self, url: &str) -> Result<WebSocket<'a>, Error> {
        self.connect_with_ca(url, None)
    }
    /// Wie `connect`, mit zusätzlich vertrauenswürdigen Zertifikaten (PEM-Datei).
    pub fn connect_with_ca(&self, url: &str, ca_file: Option<&str>) -> Result<WebSocket<'a>, Error> {
        let u = c_path(url)?;
        let mut w = std::ptr::null_mut();
        match ca_file {
            None => check(unsafe { (self.table.connect)(u.as_ptr(), &mut w) })?,
            Some(ca) => {
                let end = std::mem::offset_of!(sys::nhal_net_websocket_v1, connect_ex) + std::mem::size_of::<usize>();
                if (self.table.struct_size as usize) < end {
                    return Err(missing(NetWebSocket::NAME, "connect_ex"));
                }
                let c = c_path(ca)?;
                let o = sys::nhal_ws_options { ca_file: c.as_ptr() };
                check(unsafe { (self.table.connect_ex)(u.as_ptr(), &o, &mut w) })?
            }
        }
        Ok(WebSocket { table: self.table, raw: w })
    }
}

/// Offene WebSocket-Verbindung; `Drop` gibt sie frei.
pub struct WebSocket<'a> {
    table: &'a sys::nhal_net_websocket_v1,
    raw: *mut sys::nhal_ws,
}

impl WebSocket<'_> {
    pub fn state(&mut self) -> WsState {
        match unsafe { (self.table.state)(self.raw) } {
            sys::NHAL_WS_CONNECTING => WsState::Connecting,
            sys::NHAL_WS_OPEN => WsState::Open,
            sys::NHAL_WS_CLOSING => WsState::Closing,
            _ => WsState::Closed,
        }
    }
    pub fn send(&mut self, data: &[u8], text: bool) -> Result<(), Error> {
        check(unsafe { (self.table.send)(self.raw, data.as_ptr().cast(), data.len(), text) })
    }
    pub fn send_text(&mut self, text: &str) -> Result<(), Error> {
        self.send(text.as_bytes(), true)
    }
    /// Nächste Nachricht; `Code::Busy` = gerade keine, `Code::Unavailable` = geschlossen und leer.
    pub fn recv(&mut self, capacity: usize) -> Result<WsMessage, Error> {
        let mut buf = vec![0u8; capacity];
        let mut m = sys::nhal_ws_message { size: 0, text: false, truncated: false };
        check(unsafe { (self.table.recv)(self.raw, buf.as_mut_ptr().cast(), buf.len(), &mut m) })?;
        buf.truncate(m.size.min(capacity));
        Ok(WsMessage { data: buf, text: m.text, truncated: m.truncated })
    }
    /// Ok = etwas ist passiert, `Code::Busy` = Zeit um.
    pub fn wait(&mut self, timeout_ms: u32) -> Result<(), Error> {
        check(unsafe { (self.table.wait)(self.raw, timeout_ms) })
    }
    /// Schließen anstoßen; code 1000 = normal, reason höchstens 123 Bytes.
    pub fn close(&mut self, code: u16, reason: &str) -> Result<(), Error> {
        let r = c_path(reason)?;
        check(unsafe { (self.table.close)(self.raw, code, r.as_ptr()) })
    }
    /// Code aus der Close-Nachricht der Gegenstelle, 1006 ohne, 0 solange offen.
    pub fn close_code(&mut self) -> u16 {
        unsafe { (self.table.close_code)(self.raw) }
    }
}

impl Drop for WebSocket<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.destroy)(self.raw) };
    }
}

impl Context {
    /// Lokale Prozess-Verbindungen aus ipc.local_socket, falls aktiv.
    pub fn ipc(&self) -> Option<Ipc<'_>> {
        self.table::<IpcLocal>().map(|t| Ipc { table: t })
    }
    /// Programme starten und beaufsichtigen aus proc.spawn, falls aktiv.
    pub fn processes(&self) -> Option<Processes<'_>> {
        self.table::<ProcSpawn>().map(|t| Processes { table: t })
    }
    /// WebSocket-Client aus net.websocket, falls aktiv.
    pub fn websockets(&self) -> Option<WebSockets<'_>> {
        self.table::<NetWebSocket>().map(|t| WebSockets { table: t })
    }
}

/* ── sys.crash_report ───────────────────────────────────────────────────── */

pub struct SysCrashReport;
impl Feature for SysCrashReport {
    const NAME: &'static str = "sys.crash_report";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_crash_report_v1;
}

/// Speicherabzug des Systems beim Absturz.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CoreDump {
    /// Zustand vom Programmstart.
    System,
    Off,
    On,
}

/// Absturzberichte schreiben und beim nächsten Start finden.
#[derive(Clone, Copy)]
pub struct CrashReports<'a> {
    table: &'a sys::nhal_sys_crash_report_v1,
}

const CRASH_PATH_MAX: usize = 4096;

impl CrashReports<'_> {
    /// Ab jetzt schreibt ein Absturz einen Bericht nach `directory` (muss existieren).
    pub fn install(&self, directory: &str, app_name: &str, app_version: Option<&str>) -> Result<(), Error> {
        let d = c_path(directory)?;
        let n = c_path(app_name)?;
        let v = app_version.map(c_path).transpose()?;
        let desc = sys::nhal_crash_desc {
            directory: d.as_ptr(),
            app_name: n.as_ptr(),
            app_version: v.as_ref().map_or(std::ptr::null(), |v| v.as_ptr()),
        };
        check(unsafe { (self.table.install)(&desc) })
    }
    pub fn uninstall(&self) {
        unsafe { (self.table.uninstall)() }
    }
    /// Schreibt sofort einen Bericht, ohne zu beenden; liefert seinen Pfad.
    pub fn write_report(&self, reason: &str) -> Result<String, Error> {
        let r = c_path(reason)?;
        let mut buf = vec![0 as c_char; CRASH_PATH_MAX];
        check(unsafe { (self.table.write_report)(r.as_ptr(), buf.as_mut_ptr(), buf.len()) })?;
        Ok(text(buf.as_ptr()))
    }
    /// Neuester Bericht eines früheren Laufs; `None` = keiner.
    pub fn previous(&self) -> Result<Option<String>, Error> {
        let mut buf = vec![0 as c_char; CRASH_PATH_MAX];
        match check(unsafe { (self.table.previous)(buf.as_mut_ptr(), buf.len()) }) {
            Ok(()) => Ok(Some(text(buf.as_ptr()))),
            Err(e) if e.code == Code::NotFound => Ok(None),
            Err(e) => Err(e),
        }
    }
    fn has_core_dump(&self) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_sys_crash_report_v1, core_dump_info) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing(SysCrashReport::NAME, "set_core_dump"));
        }
        Ok(())
    }
    pub fn set_core_dump(&self, mode: CoreDump) -> Result<(), Error> {
        self.has_core_dump()?;
        let m = match mode {
            CoreDump::System => sys::NHAL_CRASH_CORE_DUMP_SYSTEM,
            CoreDump::Off => sys::NHAL_CRASH_CORE_DUMP_OFF,
            CoreDump::On => sys::NHAL_CRASH_CORE_DUMP_ON,
        };
        check(unsafe { (self.table.set_core_dump)(m) })
    }
    /// (würde ein Absturz jetzt einen Abzug schreiben, Muster oder Ordner – leer, wenn unbekannt)
    pub fn core_dump_info(&self) -> Result<(bool, String), Error> {
        self.has_core_dump()?;
        let mut on = false;
        let mut buf = vec![0 as c_char; CRASH_PATH_MAX];
        check(unsafe { (self.table.core_dump_info)(&mut on, buf.as_mut_ptr(), buf.len()) })?;
        Ok((on, text(buf.as_ptr())))
    }
}

impl Context {
    /// Absturzberichte aus sys.crash_report, falls aktiv.
    pub fn crash_reports(&self) -> Option<CrashReports<'_>> {
        self.table::<SysCrashReport>().map(|t| CrashReports { table: t })
    }
}

/* ── thread.scheduler ───────────────────────────────────────────────────── */

pub struct ThreadScheduler;
impl Feature for ThreadScheduler {
    const NAME: &'static str = "thread.scheduler";
    const VERSION: u32 = 1;
    type Table = sys::nhal_thread_scheduler_v1;
}

/// Priorität einer Aufgabe: bereite Aufgaben laufen High vor Normal vor Low.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Priority {
    High,
    Normal,
    Low,
}

/// Handle einer Aufgabe (ein Wert; nach Abschluss meldet es weiter "fertig").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Task(sys::nhal_task);

impl Task {
    /// Ungültiges Handle; zählt als fertig.
    pub const NONE: Task = Task(sys::nhal_task { index: 0, generation: 0 });
}

/// Task-Scheduler mit Abhängigkeiten und Prioritäten aus thread.scheduler.
#[derive(Clone, Copy)]
pub struct Scheduler<'a> {
    table: &'a sys::nhal_thread_scheduler_v1,
}

type Job = Box<dyn FnOnce() + Send + 'static>;

unsafe extern "C" fn run_job(user: *mut std::ffi::c_void) {
    let job = unsafe { Box::from_raw(user.cast::<Job>()) };
    /* Ein Panic darf nicht über die C-Grenze laufen. */
    if std::panic::catch_unwind(std::panic::AssertUnwindSafe(*job)).is_err() {
        eprintln!("nhal: Aufgabe im thread.scheduler ist abgebrochen (panic)");
    }
}

impl Scheduler<'_> {
    /// Reiht `job` ein; er startet, wenn alle `deps` fertig sind. `Code::Busy` = Tabelle voll.
    pub fn submit<F: FnOnce() + Send + 'static>(&self, priority: Priority, deps: &[Task], job: F) -> Result<Task, Error> {
        let p = match priority {
            Priority::High => sys::NHAL_TASK_HIGH,
            Priority::Normal => sys::NHAL_TASK_NORMAL,
            Priority::Low => sys::NHAL_TASK_LOW,
        };
        let raw: Vec<sys::nhal_task> = deps.iter().map(|t| t.0).collect();
        let user = Box::into_raw(Box::new(Box::new(job) as Job));
        let mut out = Task::NONE.0;
        let s = unsafe { (self.table.submit)(Some(run_job), user.cast(), p, raw.as_ptr(), raw.len() as u32, &mut out) };
        if let Err(e) = check(s) {
            drop(unsafe { Box::from_raw(user) }); /* nicht eingereiht: selbst freigeben */
            return Err(e);
        }
        Ok(Task(out))
    }
    pub fn is_done(&self, task: Task) -> bool {
        unsafe { (self.table.is_done)(task.0) }
    }
    /// Wartet auf `task` und führt währenddessen selbst bereite Aufgaben aus.
    pub fn wait(&self, task: Task) {
        unsafe { (self.table.wait)(task.0) }
    }
    pub fn wait_all(&self) {
        unsafe { (self.table.wait_all)() }
    }
    /// Eigene Worker-Threads; 0 = Aufgaben laufen sofort im aufrufenden Thread.
    pub fn worker_count(&self) -> u32 {
        unsafe { (self.table.worker_count)() }
    }
    /// Größe der Task-Tabelle.
    pub fn capacity(&self) -> u32 {
        unsafe { (self.table.capacity)() }
    }
}

impl Context {
    /// Task-Scheduler aus thread.scheduler, falls aktiv.
    pub fn scheduler(&self) -> Option<Scheduler<'_>> {
        self.table::<ThreadScheduler>().map(|t| Scheduler { table: t })
    }
}

/* ── window.basic ───────────────────────────────────────────────────────── */

pub struct WindowBasic;
impl Feature for WindowBasic {
    const NAME: &'static str = "window.basic";
    const VERSION: u32 = 1;
    type Table = sys::nhal_window_basic_v1;
}

/// Taste nach Position auf einer US-Tastatur (wie `nhal_key`); unbekannte Werte bleiben erhalten.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Key(pub u32);

#[allow(non_upper_case_globals)]
impl Key {
    pub const UNKNOWN: Key = Key(0);
    pub const A: Key = Key(1);
    pub const B: Key = Key(2);
    pub const C: Key = Key(3);
    pub const D: Key = Key(4);
    pub const E: Key = Key(5);
    pub const F: Key = Key(6);
    pub const G: Key = Key(7);
    pub const H: Key = Key(8);
    pub const I: Key = Key(9);
    pub const J: Key = Key(10);
    pub const K: Key = Key(11);
    pub const L: Key = Key(12);
    pub const M: Key = Key(13);
    pub const N: Key = Key(14);
    pub const O: Key = Key(15);
    pub const P: Key = Key(16);
    pub const Q: Key = Key(17);
    pub const R: Key = Key(18);
    pub const S: Key = Key(19);
    pub const T: Key = Key(20);
    pub const U: Key = Key(21);
    pub const V: Key = Key(22);
    pub const W: Key = Key(23);
    pub const X: Key = Key(24);
    pub const Y: Key = Key(25);
    pub const Z: Key = Key(26);
    pub const D0: Key = Key(27);
    pub const D1: Key = Key(28);
    pub const D2: Key = Key(29);
    pub const D3: Key = Key(30);
    pub const D4: Key = Key(31);
    pub const D5: Key = Key(32);
    pub const D6: Key = Key(33);
    pub const D7: Key = Key(34);
    pub const D8: Key = Key(35);
    pub const D9: Key = Key(36);
    pub const F1: Key = Key(37);
    pub const F2: Key = Key(38);
    pub const F3: Key = Key(39);
    pub const F4: Key = Key(40);
    pub const F5: Key = Key(41);
    pub const F6: Key = Key(42);
    pub const F7: Key = Key(43);
    pub const F8: Key = Key(44);
    pub const F9: Key = Key(45);
    pub const F10: Key = Key(46);
    pub const F11: Key = Key(47);
    pub const F12: Key = Key(48);
    pub const F13: Key = Key(49);
    pub const F14: Key = Key(50);
    pub const F15: Key = Key(51);
    pub const F16: Key = Key(52);
    pub const F17: Key = Key(53);
    pub const F18: Key = Key(54);
    pub const F19: Key = Key(55);
    pub const F20: Key = Key(56);
    pub const ENTER: Key = Key(57);
    pub const ESCAPE: Key = Key(58);
    pub const BACKSPACE: Key = Key(59);
    pub const TAB: Key = Key(60);
    pub const SPACE: Key = Key(61);
    pub const MINUS: Key = Key(62);
    pub const EQUAL: Key = Key(63);
    pub const LEFT_BRACKET: Key = Key(64);
    pub const RIGHT_BRACKET: Key = Key(65);
    pub const BACKSLASH: Key = Key(66);
    pub const SEMICOLON: Key = Key(67);
    pub const APOSTROPHE: Key = Key(68);
    pub const GRAVE: Key = Key(69);
    pub const COMMA: Key = Key(70);
    pub const PERIOD: Key = Key(71);
    pub const SLASH: Key = Key(72);
    pub const INTL_BACKSLASH: Key = Key(73);
    pub const CAPS_LOCK: Key = Key(74);
    pub const LEFT_SHIFT: Key = Key(75);
    pub const RIGHT_SHIFT: Key = Key(76);
    pub const LEFT_CTRL: Key = Key(77);
    pub const RIGHT_CTRL: Key = Key(78);
    pub const LEFT_ALT: Key = Key(79);
    pub const RIGHT_ALT: Key = Key(80);
    pub const LEFT_SUPER: Key = Key(81);
    pub const RIGHT_SUPER: Key = Key(82);
    pub const UP: Key = Key(83);
    pub const DOWN: Key = Key(84);
    pub const LEFT: Key = Key(85);
    pub const RIGHT: Key = Key(86);
    pub const HOME: Key = Key(87);
    pub const END: Key = Key(88);
    pub const PAGE_UP: Key = Key(89);
    pub const PAGE_DOWN: Key = Key(90);
    pub const INSERT: Key = Key(91);
    pub const DELETE: Key = Key(92);
    pub const PRINT_SCREEN: Key = Key(93);
    pub const SCROLL_LOCK: Key = Key(94);
    pub const PAUSE: Key = Key(95);
    pub const MENU: Key = Key(96);
    pub const NUM_LOCK: Key = Key(97);
    pub const KP_0: Key = Key(98);
    pub const KP_1: Key = Key(99);
    pub const KP_2: Key = Key(100);
    pub const KP_3: Key = Key(101);
    pub const KP_4: Key = Key(102);
    pub const KP_5: Key = Key(103);
    pub const KP_6: Key = Key(104);
    pub const KP_7: Key = Key(105);
    pub const KP_8: Key = Key(106);
    pub const KP_9: Key = Key(107);
    pub const KP_DECIMAL: Key = Key(108);
    pub const KP_DIVIDE: Key = Key(109);
    pub const KP_MULTIPLY: Key = Key(110);
    pub const KP_SUBTRACT: Key = Key(111);
    pub const KP_ADD: Key = Key(112);
    pub const KP_ENTER: Key = Key(113);
    pub const KP_EQUAL: Key = Key(114);
}

/// Modifikatortasten (Bits wie NHAL_MOD_*).
pub mod mods {
    pub const SHIFT: u32 = 1 << 0;
    pub const CTRL: u32 = 1 << 1;
    pub const ALT: u32 = 1 << 2;
    pub const SUPER: u32 = 1 << 3;
    pub const CAPS_LOCK: u32 = 1 << 4;
}

/// Fensteroptionen (Bits wie NHAL_WINDOW_*).
pub mod window_flags {
    pub const RESIZABLE: u32 = 1 << 0;
    pub const HIDDEN: u32 = 1 << 1;
    pub const BORDERLESS: u32 = 1 << 2;
    pub const HIGH_DPI: u32 = 1 << 3;
    /// Nimmt beim Anlegen, show und raise keinen Fokus (Testläufe, Werkzeuge im Hintergrund).
    pub const NO_ACTIVATE: u32 = 1 << 4;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MouseButton {
    Left,
    Right,
    Middle,
    X1,
    X2,
    Other(u32),
}

impl MouseButton {
    fn from_raw(v: c_int) -> MouseButton {
        match v {
            0 => MouseButton::Left,
            1 => MouseButton::Right,
            2 => MouseButton::Middle,
            3 => MouseButton::X1,
            4 => MouseButton::X2,
            v => MouseButton::Other(v as u32),
        }
    }
    fn to_raw(self) -> c_int {
        match self {
            MouseButton::Left => 0,
            MouseButton::Right => 1,
            MouseButton::Middle => 2,
            MouseButton::X1 => 3,
            MouseButton::X2 => 4,
            MouseButton::Other(v) => v as c_int,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PointerPhase {
    Down,
    Move,
    Up,
    Cancel,
}

impl PointerPhase {
    fn from_raw(v: c_int) -> PointerPhase {
        match v {
            0 => PointerPhase::Down,
            1 => PointerPhase::Move,
            2 => PointerPhase::Up,
            _ => PointerPhase::Cancel,
        }
    }
    fn to_raw(self) -> c_int {
        self as c_int
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct KeyEvent {
    pub key: Key,
    pub mods: u32,
    pub repeat: bool,
    /// Roher Tastencode der Plattform, nur zur Diagnose.
    pub native: u32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MouseEvent {
    pub x: f32,
    pub y: f32,
    pub dx: f32,
    pub dy: f32,
    pub button: MouseButton,
    /// Gedrückte Tasten nach dem Ereignis, Bit = MouseButton.
    pub buttons: u32,
    pub clicks: u32,
    pub mods: u32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct WheelEvent {
    pub dx: f32,
    pub dy: f32,
    pub precise: bool,
    pub mods: u32,
    pub x: f32,
    pub y: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Default)]
pub struct WindowSize {
    pub width: u32,
    pub height: u32,
    pub pixel_width: u32,
    pub pixel_height: u32,
    pub scale: f32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TouchEvent {
    pub id: u64,
    pub phase: PointerPhase,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PenEvent {
    pub id: u64,
    pub phase: PointerPhase,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
    pub tilt_x: f32,
    pub tilt_y: f32,
    pub eraser: bool,
    pub contact: bool,
    pub buttons: u32,
}

/// Was passiert ist.
#[derive(Clone, Debug, PartialEq)]
pub enum EventKind {
    Quit,
    WindowClose,
    Resize(WindowSize),
    Focus,
    Blur,
    KeyDown(KeyEvent),
    KeyUp(KeyEvent),
    TextInput(String),
    TextEditing { text: String, cursor: i32, selection_length: i32 },
    MouseMove(MouseEvent),
    MouseDown(MouseEvent),
    MouseUp(MouseEvent),
    MouseWheel(WheelEvent),
    MouseEnter(MouseEvent),
    MouseLeave(MouseEvent),
    FileDrop { path: String, x: f32, y: f32, index: u32, count: u32 },
    Touch(TouchEvent),
    Pen(PenEvent),
    /// Ereignisart, die diese Bindings noch nicht kennen.
    Other(u32),
}

/// Ereignis aus der Warteschlange von window.basic.
#[derive(Clone, Debug, PartialEq)]
pub struct Event {
    /// Fenster-ID, 0 = ohne Fenster (Quit).
    pub window: u32,
    /// Sekunden, monoton; nur Abstände sind aussagekräftig.
    pub time: f64,
    /// Über push_event eingespeist.
    pub synthetic: bool,
    pub kind: EventKind,
}

impl Event {
    pub fn new(window: u32, kind: EventKind) -> Event {
        Event { window, time: 0.0, synthetic: true, kind }
    }

    /// Rohes C-Ereignis; ein Text darin zeigt in `keep` und gilt, solange `keep` lebt.
    fn to_raw(&self, keep: &mut Option<CString>) -> Result<sys::nhal_input_event, Error> {
        let mut cstr = |s: &str| -> Result<*const c_char, Error> {
            *keep = Some(c_path(s)?);
            Ok(keep.as_ref().unwrap().as_ptr())
        };
        let mut raw: sys::nhal_input_event = unsafe { std::mem::zeroed() };
        raw.window = self.window;
        raw.time = self.time;
        raw.synthetic = self.synthetic;
        let key = |k: &KeyEvent| sys::nhal_key_event { key: k.key.0 as c_int, mods: k.mods, repeat: k.repeat, native: k.native };
        let mouse = |m: &MouseEvent| sys::nhal_mouse_event {
            x: m.x,
            y: m.y,
            dx: m.dx,
            dy: m.dy,
            button: m.button.to_raw(),
            buttons: m.buttons,
            clicks: m.clicks,
            mods: m.mods,
        };
        let (t, data) = match &self.kind {
            EventKind::Quit => (sys::NHAL_EVENT_QUIT, None),
            EventKind::WindowClose => (sys::NHAL_EVENT_WINDOW_CLOSE, None),
            EventKind::Resize(s) => (
                sys::NHAL_EVENT_WINDOW_RESIZE,
                Some(sys::nhal_input_event_data {
                    resize: sys::nhal_resize_event {
                        width: s.width,
                        height: s.height,
                        pixel_width: s.pixel_width,
                        pixel_height: s.pixel_height,
                        scale: s.scale,
                    },
                }),
            ),
            EventKind::Focus => (sys::NHAL_EVENT_WINDOW_FOCUS, None),
            EventKind::Blur => (sys::NHAL_EVENT_WINDOW_BLUR, None),
            EventKind::KeyDown(k) => (sys::NHAL_EVENT_KEY_DOWN, Some(sys::nhal_input_event_data { key: key(k) })),
            EventKind::KeyUp(k) => (sys::NHAL_EVENT_KEY_UP, Some(sys::nhal_input_event_data { key: key(k) })),
            EventKind::TextInput(s) => (
                sys::NHAL_EVENT_TEXT_INPUT,
                Some(sys::nhal_input_event_data { text: sys::nhal_text_event { text: cstr(s)?, cursor: -1, selection_length: 0 } }),
            ),
            EventKind::TextEditing { text, cursor, selection_length } => (
                sys::NHAL_EVENT_TEXT_EDITING,
                Some(sys::nhal_input_event_data {
                    text: sys::nhal_text_event { text: cstr(text)?, cursor: *cursor, selection_length: *selection_length },
                }),
            ),
            EventKind::MouseMove(m) => (sys::NHAL_EVENT_MOUSE_MOVE, Some(sys::nhal_input_event_data { mouse: mouse(m) })),
            EventKind::MouseDown(m) => (sys::NHAL_EVENT_MOUSE_DOWN, Some(sys::nhal_input_event_data { mouse: mouse(m) })),
            EventKind::MouseUp(m) => (sys::NHAL_EVENT_MOUSE_UP, Some(sys::nhal_input_event_data { mouse: mouse(m) })),
            EventKind::MouseWheel(w) => (
                sys::NHAL_EVENT_MOUSE_WHEEL,
                Some(sys::nhal_input_event_data {
                    wheel: sys::nhal_wheel_event { dx: w.dx, dy: w.dy, precise: w.precise, mods: w.mods, x: w.x, y: w.y },
                }),
            ),
            EventKind::MouseEnter(m) => (sys::NHAL_EVENT_MOUSE_ENTER, Some(sys::nhal_input_event_data { mouse: mouse(m) })),
            EventKind::MouseLeave(m) => (sys::NHAL_EVENT_MOUSE_LEAVE, Some(sys::nhal_input_event_data { mouse: mouse(m) })),
            EventKind::FileDrop { path, x, y, index, count } => (
                sys::NHAL_EVENT_FILE_DROP,
                Some(sys::nhal_input_event_data {
                    drop: sys::nhal_drop_event { path: cstr(path)?, x: *x, y: *y, index: *index, count: *count },
                }),
            ),
            EventKind::Touch(p) => (
                sys::NHAL_EVENT_TOUCH,
                Some(sys::nhal_input_event_data {
                    touch: sys::nhal_touch_event { id: p.id, phase: p.phase.to_raw(), x: p.x, y: p.y, pressure: p.pressure },
                }),
            ),
            EventKind::Pen(p) => (
                sys::NHAL_EVENT_PEN,
                Some(sys::nhal_input_event_data {
                    pen: sys::nhal_pen_event {
                        id: p.id,
                        phase: p.phase.to_raw(),
                        x: p.x,
                        y: p.y,
                        pressure: p.pressure,
                        tilt_x: p.tilt_x,
                        tilt_y: p.tilt_y,
                        eraser: p.eraser,
                        contact: p.contact,
                        buttons: p.buttons,
                    },
                }),
            ),
            EventKind::Other(t) => (*t as c_int, None),
        };
        raw.type_ = t;
        if let Some(d) = data {
            raw.data = d;
        }
        Ok(raw)
    }

    fn from_raw(e: &sys::nhal_input_event) -> Event {
        let d = &e.data;
        let key = |k: &sys::nhal_key_event| KeyEvent { key: Key(k.key as u32), mods: k.mods, repeat: k.repeat, native: k.native };
        let mouse = |m: &sys::nhal_mouse_event| MouseEvent {
            x: m.x,
            y: m.y,
            dx: m.dx,
            dy: m.dy,
            button: MouseButton::from_raw(m.button),
            buttons: m.buttons,
            clicks: m.clicks,
            mods: m.mods,
        };
        let opt_text = |p: *const c_char| if p.is_null() { String::new() } else { text(p) };
        /* Die Union wird nur über das Feld gelesen, das zu type_ gehört. */
        let kind = unsafe {
            match e.type_ {
                sys::NHAL_EVENT_QUIT => EventKind::Quit,
                sys::NHAL_EVENT_WINDOW_CLOSE => EventKind::WindowClose,
                sys::NHAL_EVENT_WINDOW_RESIZE => EventKind::Resize(WindowSize {
                    width: d.resize.width,
                    height: d.resize.height,
                    pixel_width: d.resize.pixel_width,
                    pixel_height: d.resize.pixel_height,
                    scale: d.resize.scale,
                }),
                sys::NHAL_EVENT_WINDOW_FOCUS => EventKind::Focus,
                sys::NHAL_EVENT_WINDOW_BLUR => EventKind::Blur,
                sys::NHAL_EVENT_KEY_DOWN => EventKind::KeyDown(key(&d.key)),
                sys::NHAL_EVENT_KEY_UP => EventKind::KeyUp(key(&d.key)),
                sys::NHAL_EVENT_TEXT_INPUT => EventKind::TextInput(opt_text(d.text.text)),
                sys::NHAL_EVENT_TEXT_EDITING => EventKind::TextEditing {
                    text: opt_text(d.text.text),
                    cursor: d.text.cursor,
                    selection_length: d.text.selection_length,
                },
                sys::NHAL_EVENT_MOUSE_MOVE => EventKind::MouseMove(mouse(&d.mouse)),
                sys::NHAL_EVENT_MOUSE_DOWN => EventKind::MouseDown(mouse(&d.mouse)),
                sys::NHAL_EVENT_MOUSE_UP => EventKind::MouseUp(mouse(&d.mouse)),
                sys::NHAL_EVENT_MOUSE_WHEEL => EventKind::MouseWheel(WheelEvent {
                    dx: d.wheel.dx,
                    dy: d.wheel.dy,
                    precise: d.wheel.precise,
                    mods: d.wheel.mods,
                    x: d.wheel.x,
                    y: d.wheel.y,
                }),
                sys::NHAL_EVENT_MOUSE_ENTER => EventKind::MouseEnter(mouse(&d.mouse)),
                sys::NHAL_EVENT_MOUSE_LEAVE => EventKind::MouseLeave(mouse(&d.mouse)),
                sys::NHAL_EVENT_FILE_DROP => EventKind::FileDrop {
                    path: opt_text(d.drop.path),
                    x: d.drop.x,
                    y: d.drop.y,
                    index: d.drop.index,
                    count: d.drop.count,
                },
                sys::NHAL_EVENT_TOUCH => EventKind::Touch(TouchEvent {
                    id: d.touch.id,
                    phase: PointerPhase::from_raw(d.touch.phase),
                    x: d.touch.x,
                    y: d.touch.y,
                    pressure: d.touch.pressure,
                }),
                sys::NHAL_EVENT_PEN => EventKind::Pen(PenEvent {
                    id: d.pen.id,
                    phase: PointerPhase::from_raw(d.pen.phase),
                    x: d.pen.x,
                    y: d.pen.y,
                    pressure: d.pen.pressure,
                    tilt_x: d.pen.tilt_x,
                    tilt_y: d.pen.tilt_y,
                    eraser: d.pen.eraser,
                    contact: d.pen.contact,
                    buttons: d.pen.buttons,
                }),
                t => EventKind::Other(t as u32),
            }
        };
        Event { window: e.window, time: e.time, synthetic: e.synthetic, kind }
    }
}

/// Fenster und Ereignisse aus window.basic. macOS: nur im Hauptthread.
#[derive(Clone, Copy)]
pub struct Windows<'a> {
    table: &'a sys::nhal_window_basic_v1,
}

impl<'a> Windows<'a> {
    /// Neues Fenster; width/height 0 = 1280×720; flags aus `window_flags`.
    pub fn create(&self, title: &str, width: u32, height: u32, flags: u32) -> Result<Window<'a>, Error> {
        let t = c_path(title)?;
        let desc = sys::nhal_window_desc { title: t.as_ptr(), width, height, flags, canvas: std::ptr::null() };
        let mut id = 0u32;
        check(unsafe { (self.table.create)(&desc, &mut id) })?;
        Ok(Window { table: self.table, id })
    }
    /// Ereignisse vom System holen (nicht blockierend).
    pub fn poll_events(&self) {
        unsafe { (self.table.poll_events)() }
    }
    /// Wie poll_events, wartet aber bis zu `timeout_ms`; true = es kam eins.
    pub fn wait_events(&self, timeout_ms: u32) -> bool {
        unsafe { (self.table.wait_events)(timeout_ms) }
    }
    /// Nächstes Ereignis aus der Warteschlange.
    pub fn next_event(&self) -> Option<Event> {
        let mut e = std::mem::MaybeUninit::<sys::nhal_input_event>::zeroed();
        if unsafe { (self.table.next_event)(e.as_mut_ptr()) } {
            Some(Event::from_raw(unsafe { &e.assume_init() }))
        } else {
            None
        }
    }
    /// Seit dem Start verlorene Ereignisse (Warteschlange voll).
    pub fn dropped_events(&self) -> u64 {
        unsafe { (self.table.dropped_events)() }
    }
    /// Fertiges Ereignis einreihen (für Tests und Replays); `synthetic` setzt NHAL selbst.
    pub fn push_event(&self, event: &Event) -> Result<(), Error> {
        let mut keep = None;
        let raw = event.to_raw(&mut keep)?;
        check(unsafe { (self.table.push_event)(&raw) }) /* NHAL kopiert den Text beim Einreihen */
    }
    /// Beschriftung einer Taste im aktuellen Tastaturlayout (Zeichentasten, z. B. `Key::Y` → "Z"
    /// auf deutscher Tastatur) bzw. fester englischer Name ("Enter", "F5", "Keypad 7").
    pub fn key_name(&self, key: Key) -> Result<String, Error> {
        if !has_window_fn(self.table, std::mem::offset_of!(sys::nhal_window_basic_v1, key_name)) {
            return Err(missing("window.basic", "key_name"));
        }
        read_text(|p, cap, n| unsafe { (self.table.key_name)(key.0 as c_int, p, cap, n) })
    }
    /// Text in die Zwischenablage des Systems ("" leert sie).
    pub fn set_clipboard_text(&self, text: &str) -> Result<(), Error> {
        if !has_window_fn(self.table, std::mem::offset_of!(sys::nhal_window_basic_v1, clipboard_text)) {
            return Err(missing("window.basic", "set_clipboard_text"));
        }
        let t = c_path(text)?;
        check(unsafe { (self.table.set_clipboard_text)(t.as_ptr()) })
    }
    /// Text aus der Zwischenablage ("" = keiner).
    pub fn clipboard_text(&self) -> Result<String, Error> {
        if !has_window_fn(self.table, std::mem::offset_of!(sys::nhal_window_basic_v1, clipboard_text)) {
            return Err(missing("window.basic", "clipboard_text"));
        }
        read_text(|p, cap, n| unsafe { (self.table.clipboard_text)(p, cap, n) })
    }
    /// Ruft `frame` pro Bild auf, bis es false liefert (nativ kehrt run danach zurück).
    /// Im Web kehrt run sofort zurück; dort ist diese Hülle nicht nutzbar.
    pub fn run<F: FnMut() -> bool>(&self, frame: F) -> Result<(), Error> {
        unsafe extern "C" fn tramp<F: FnMut() -> bool>(user: *mut std::ffi::c_void) -> bool {
            let f = unsafe { &mut *user.cast::<F>() };
            /* Ein Panic beendet die Schleife statt über die C-Grenze zu laufen. */
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or(false)
        }
        let mut frame = frame;
        check(unsafe { (self.table.run)(Some(tramp::<F>), None, (&mut frame as *mut F).cast()) })
    }
}

/// Zustand eines Fensters (`Window::set_state`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WindowState {
    Normal = 0,
    Maximized = 1,
    Minimized = 2,
}

/// Deckt `struct_size` die Funktion am Offset `offset` ab?
fn has_window_fn(t: &sys::nhal_window_basic_v1, offset: usize) -> bool {
    t.struct_size as usize >= offset + std::mem::size_of::<usize>()
}

fn read_text(f: impl Fn(*mut c_char, usize, *mut usize) -> sys::nhal_status) -> Result<String, Error> {
    let mut n = 0usize;
    check(f(std::ptr::null_mut(), 0, &mut n))?;
    let mut buf = vec![0u8; n + 1];
    check(f(buf.as_mut_ptr().cast(), buf.len(), &mut n))?;
    buf.truncate(n.min(buf.len() - 1));
    Ok(String::from_utf8_lossy(&buf).into_owned())
}

/// Offenes Fenster; `Drop` zerstört es.
pub struct Window<'a> {
    table: &'a sys::nhal_window_basic_v1,
    id: u32,
}

impl Window<'_> {
    /// ID wie in `Event::window`.
    pub fn id(&self) -> u32 {
        self.id
    }
    pub fn show(&self, visible: bool) -> Result<(), Error> {
        check(unsafe { (self.table.show)(self.id, visible) })
    }
    pub fn set_title(&self, title: &str) -> Result<(), Error> {
        let t = c_path(title)?;
        check(unsafe { (self.table.set_title)(self.id, t.as_ptr()) })
    }
    pub fn set_size(&self, width: u32, height: u32) -> Result<(), Error> {
        check(unsafe { (self.table.set_size)(self.id, width, height) })
    }
    pub fn size(&self) -> Result<WindowSize, Error> {
        let mut s = sys::nhal_window_size::default();
        check(unsafe { (self.table.size)(self.id, &mut s) })?;
        Ok(WindowSize { width: s.width, height: s.height, pixel_width: s.pixel_width, pixel_height: s.pixel_height, scale: s.scale })
    }
    pub fn focused(&self) -> bool {
        unsafe { (self.table.focused)(self.id) }
    }
    pub fn text_input(&self, enabled: bool) -> Result<(), Error> {
        check(unsafe { (self.table.text_input)(self.id, enabled) })
    }
    pub fn set_cursor_visible(&self, visible: bool) -> Result<(), Error> {
        check(unsafe { (self.table.set_cursor_visible)(self.id, visible) })
    }
    fn control(&self, what: &str) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_window_basic_v1, set_position) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing("window.basic", what));
        }
        Ok(())
    }
    /// Zeiger fangen: unsichtbar, festgehalten, nur noch Bewegung (dx, dy) – für Kameras.
    pub fn set_relative_mouse(&self, enabled: bool) -> Result<(), Error> {
        self.control("set_relative_mouse")?;
        check(unsafe { (self.table.set_relative_mouse)(self.id, enabled) })
    }
    /// Randloses Vollbild auf dem Bildschirm des Fensters; RESIZE folgt.
    pub fn set_fullscreen(&self, enabled: bool) -> Result<(), Error> {
        self.control("set_fullscreen")?;
        check(unsafe { (self.table.set_fullscreen)(self.id, enabled) })
    }
    /// Gerade im Vollbild?
    pub fn is_fullscreen(&self) -> bool {
        self.control("fullscreen").is_ok() && unsafe { (self.table.fullscreen)(self.id) }
    }
    /// Nach vorn holen, wiederherstellen, Fokus anfordern.
    pub fn raise(&self) -> Result<(), Error> {
        self.control("raise")?;
        check(unsafe { (self.table.raise)(self.id) })
    }
    /// Linke obere Ecke in Punkten; `None` = zentriert auf dem Bildschirm des Fensters.
    pub fn set_position(&self, at: Option<(i32, i32)>) -> Result<(), Error> {
        self.control("set_position")?;
        let (x, y) = at.unwrap_or((i32::MAX, i32::MAX)); /* NHAL_WINDOW_CENTERED */
        check(unsafe { (self.table.set_position)(self.id, x, y) })
    }
    /// Lage des Textcursors in Punkten (relativ zum Fensterinhalt): Dort zeigt das System
    /// die Kandidaten der Eingabemethode (Japanisch, Chinesisch, Koreanisch).
    pub fn set_text_input_rect(&self, x: i32, y: i32, w: u32, h: u32) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_window_basic_v1, set_text_input_rect) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing("window.basic", "set_text_input_rect"));
        }
        check(unsafe { (self.table.set_text_input_rect)(self.id, x, y, w, h) })
    }
    /// Normal, maximiert oder minimiert; versteckt gilt der Wunsch ab `show(true)`.
    /// Maximieren braucht `window_flags::RESIZABLE`.
    pub fn set_state(&self, state: WindowState) -> Result<(), Error> {
        if !has_window_fn(self.table, std::mem::offset_of!(sys::nhal_window_basic_v1, state)) {
            return Err(missing("window.basic", "set_state"));
        }
        check(unsafe { (self.table.set_state)(self.id, state as c_int) })
    }
    /// Aktueller Zustand (Vollbild zählt nicht dazu).
    pub fn state(&self) -> WindowState {
        if !has_window_fn(self.table, std::mem::offset_of!(sys::nhal_window_basic_v1, state)) {
            return WindowState::Normal;
        }
        match unsafe { (self.table.state)(self.id) } {
            1 => WindowState::Maximized,
            2 => WindowState::Minimized,
            _ => WindowState::Normal,
        }
    }
    /// Tastendruck durch den Weg der Plattform schicken (prüft auch die Übersetzung).
    pub fn inject_key(&self, key: Key, down: bool, mods: u32) -> Result<(), Error> {
        check(unsafe { (self.table.inject_key)(self.id, key.0 as c_int, down, mods) })
    }
}

impl Drop for Window<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.destroy)(self.id) };
    }
}

impl Context {
    /// Fenster und Ereignisse aus window.basic, falls aktiv.
    pub fn windows(&self) -> Option<Windows<'_>> {
        self.table::<WindowBasic>().map(|t| Windows { table: t })
    }
}

/* ── input.state, input.gamepad, input.actions ──────────────────────────── */

pub struct InputState;
impl Feature for InputState {
    const NAME: &'static str = "input.state";
    const VERSION: u32 = 1;
    type Table = sys::nhal_input_state_v1;
}
pub struct InputGamepad;
impl Feature for InputGamepad {
    const NAME: &'static str = "input.gamepad";
    const VERSION: u32 = 1;
    type Table = sys::nhal_input_gamepad_v1;
}
pub struct InputActions;
impl Feature for InputActions {
    const NAME: &'static str = "input.actions";
    const VERSION: u32 = 1;
    type Table = sys::nhal_input_actions_v1;
}

/// Aufgesetzter Finger.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TouchPoint {
    pub id: u64,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
}

/// Zustand von Tastatur, Maus und Touch mit Flanken pro Frame.
#[derive(Clone, Copy)]
pub struct Input<'a> {
    table: &'a sys::nhal_input_state_v1,
}

impl Input<'_> {
    pub fn begin_frame(&self) {
        unsafe { (self.table.begin_frame)() }
    }
    pub fn feed(&self, event: &Event) -> Result<(), Error> {
        let mut keep = None;
        let raw = event.to_raw(&mut keep)?;
        unsafe { (self.table.feed)(&raw) };
        Ok(())
    }
    /// Alles los, ohne Flanken.
    pub fn reset(&self) {
        unsafe { (self.table.reset)() }
    }
    /// Nur Ereignisse dieses Fensters; 0 = alle.
    pub fn filter_window(&self, window: u32) {
        unsafe { (self.table.filter_window)(window) }
    }
    pub fn key_down(&self, key: Key) -> bool {
        unsafe { (self.table.key_down)(key.0 as c_int) }
    }
    pub fn key_pressed(&self, key: Key) -> bool {
        unsafe { (self.table.key_pressed)(key.0 as c_int) }
    }
    pub fn key_released(&self, key: Key) -> bool {
        unsafe { (self.table.key_released)(key.0 as c_int) }
    }
    pub fn mods(&self) -> u32 {
        unsafe { (self.table.mods)() }
    }
    pub fn mouse_down(&self, button: MouseButton) -> bool {
        unsafe { (self.table.mouse_down)(button.to_raw()) }
    }
    pub fn mouse_pressed(&self, button: MouseButton) -> bool {
        unsafe { (self.table.mouse_pressed)(button.to_raw()) }
    }
    pub fn mouse_released(&self, button: MouseButton) -> bool {
        unsafe { (self.table.mouse_released)(button.to_raw()) }
    }
    /// clicks des letzten Drückens im Frame, sonst 0.
    pub fn mouse_clicks(&self, button: MouseButton) -> u32 {
        unsafe { (self.table.mouse_clicks)(button.to_raw()) }
    }
    fn pair(f: unsafe extern "C" fn(*mut f32, *mut f32)) -> (f32, f32) {
        let (mut a, mut b) = (0f32, 0f32);
        unsafe { f(&mut a, &mut b) };
        (a, b)
    }
    pub fn mouse_position(&self) -> (f32, f32) {
        Self::pair(self.table.mouse_position)
    }
    /// Summe der Bewegungen im Frame.
    pub fn mouse_delta(&self) -> (f32, f32) {
        Self::pair(self.table.mouse_delta)
    }
    /// Summe der Raddrehung im Frame.
    pub fn wheel(&self) -> (f32, f32) {
        Self::pair(self.table.wheel)
    }
    pub fn mouse_inside(&self) -> bool {
        unsafe { (self.table.mouse_inside)() }
    }
    /// Text des Frames (UTF-8).
    pub fn text(&self) -> String {
        let p = unsafe { (self.table.text)() };
        if p.is_null() { String::new() } else { text(p) }
    }
    pub fn touches(&self) -> Vec<TouchPoint> {
        let n = unsafe { (self.table.touch_count)() };
        (0..n)
            .filter_map(|i| {
                let mut t = sys::nhal_touch_point::default();
                unsafe { (self.table.touch_at)(i, &mut t) }.then_some(TouchPoint { id: t.id, x: t.x, y: t.y, pressure: t.pressure })
            })
            .collect()
    }
}

/// Knöpfe (Bits wie NHAL_GAMEPAD_*), Positionen wie beim Standard-Gamepad.
pub mod gamepad_buttons {
    pub const SOUTH: u32 = 1 << 0;
    pub const EAST: u32 = 1 << 1;
    pub const WEST: u32 = 1 << 2;
    pub const NORTH: u32 = 1 << 3;
    pub const LEFT_SHOULDER: u32 = 1 << 4;
    pub const RIGHT_SHOULDER: u32 = 1 << 5;
    pub const BACK: u32 = 1 << 6;
    pub const START: u32 = 1 << 7;
    pub const LEFT_STICK: u32 = 1 << 8;
    pub const RIGHT_STICK: u32 = 1 << 9;
    pub const DPAD_UP: u32 = 1 << 10;
    pub const DPAD_DOWN: u32 = 1 << 11;
    pub const DPAD_LEFT: u32 = 1 << 12;
    pub const DPAD_RIGHT: u32 = 1 << 13;
    pub const GUIDE: u32 = 1 << 14;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GamepadAxis {
    LeftX = 0,
    LeftY = 1,
    RightX = 2,
    RightY = 3,
    LeftTrigger = 4,
    RightTrigger = 5,
}

/// Zustand eines Gamepad-Platzes.
#[derive(Clone, Debug, PartialEq)]
pub struct GamepadState {
    pub connected: bool,
    pub standard_mapping: bool,
    pub buttons: u32,
    pub axes: [f32; 6],
    pub name: String,
}

/// Gamepads aus input.gamepad (bis zu 8 Plätze).
#[derive(Clone, Copy)]
pub struct Gamepads<'a> {
    table: &'a sys::nhal_input_gamepad_v1,
}

impl Gamepads<'_> {
    pub fn poll(&self) {
        unsafe { (self.table.poll)() }
    }
    /// None bei ungültigem Platz; sonst gefüllt, auch wenn nichts verbunden ist.
    pub fn state(&self, slot: u32) -> Option<GamepadState> {
        let mut s = sys::nhal_gamepad_state { connected: false, standard_mapping: false, buttons: 0, axes: [0.0; 6], name: [0; 64] };
        if !unsafe { (self.table.state)(slot, &mut s) } {
            return None;
        }
        s.name[63] = 0;
        Some(GamepadState {
            connected: s.connected,
            standard_mapping: s.standard_mapping,
            buttons: s.buttons,
            axes: s.axes,
            name: text(s.name.as_ptr()),
        })
    }
    pub fn connected_count(&self) -> u32 {
        unsafe { (self.table.connected_count)() }
    }
    fn feedback(&self, what: &str) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_input_gamepad_v1, trigger_resistance) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return Err(missing("input.gamepad", what));
        }
        Ok(())
    }
    /// Was das Gerät auf dem Platz kann; leer bei leerem Platz oder altem Backend.
    pub fn features(&self, slot: u32) -> GamepadFeatures {
        if self.feedback("features").is_err() {
            return GamepadFeatures { rumble: false, trigger_resistance: false };
        }
        let f = unsafe { (self.table.features)(slot) };
        GamepadFeatures {
            rumble: f & sys::NHAL_GAMEPAD_FEATURE_RUMBLE != 0,
            trigger_resistance: f & sys::NHAL_GAMEPAD_FEATURE_TRIGGER_RESISTANCE != 0,
        }
    }
    /// Vibration: schwerer (low) und leichter Motor (high), je 0..1, für `duration_ms`.
    /// Ein neuer Aufruf ersetzt den alten; 0 ms oder beide 0 hält an.
    pub fn rumble(&self, slot: u32, low: f32, high: f32, duration_ms: u32) -> Result<(), Error> {
        self.feedback("rumble")?;
        check(unsafe { (self.table.rumble)(slot, low, high, duration_ms) })
    }
    /// Widerstand im Trigger ab Stellung `start` (0..1) mit `strength` (0..1; 0 = aus). Nur DualSense.
    pub fn trigger_resistance(&self, slot: u32, right: bool, start: f32, strength: f32) -> Result<(), Error> {
        self.feedback("trigger_resistance")?;
        check(unsafe { (self.table.trigger_resistance)(slot, right, start, strength) })
    }
}

/// Fähigkeiten eines Gamepads (input.gamepad, features).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct GamepadFeatures {
    pub rumble: bool,
    pub trigger_resistance: bool,
}

/// Woran eine Aktion hängt.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Binding {
    Key(Key),
    MouseButton(MouseButton),
    MouseWheelX,
    MouseWheelY,
    /// Ein Bit aus `gamepad_buttons`.
    GamepadButton(u32),
    GamepadAxis(GamepadAxis),
}

/// Aktion aus input.actions (ID aus define/find).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Action(pub i32);

/// Aktionen statt Tasten ("jump" statt Leertaste).
#[derive(Clone, Copy)]
pub struct Actions<'a> {
    table: &'a sys::nhal_input_actions_v1,
}

impl Actions<'_> {
    /// Gleicher Name → dieselbe Aktion; `InvalidArgument` bei leerem/zu langem Namen oder voller Tabelle.
    pub fn define(&self, name: &str) -> Result<Action, Error> {
        let n = c_path(name)?;
        match unsafe { (self.table.define)(n.as_ptr()) } {
            -1 => Err(Error {
                code: Code::InvalidArgument,
                feature: Some(InputActions::NAME.to_string()),
                reason: "Name leer oder zu lang, oder Tabelle voll".to_string(),
            }),
            id => Ok(Action(id)),
        }
    }
    pub fn find(&self, name: &str) -> Option<Action> {
        let n = c_path(name).ok()?;
        match unsafe { (self.table.find)(n.as_ptr()) } {
            -1 => None,
            id => Some(Action(id)),
        }
    }
    /// scale 0 gilt als 1; deadzone nur für Achsen (0..1).
    pub fn bind(&self, action: Action, binding: Binding, scale: f32, deadzone: f32) -> Result<(), Error> {
        let (kind, code) = match binding {
            Binding::Key(k) => (1, k.0),
            Binding::MouseButton(b) => (2, b.to_raw() as u32),
            Binding::MouseWheelX => (3, 0),
            Binding::MouseWheelY => (4, 0),
            Binding::GamepadButton(b) => (5, b),
            Binding::GamepadAxis(a) => (6, a as u32),
        };
        let b = sys::nhal_action_binding { kind, code, scale, deadzone };
        check(unsafe { (self.table.bind)(action.0, &b) })
    }
    pub fn unbind_all(&self, action: Action) {
        unsafe { (self.table.unbind_all)(action.0) }
    }
    pub fn clear(&self) {
        unsafe { (self.table.clear)() }
    }
    /// move_x, move_y, look_x, look_y, jump, confirm, cancel, pause … (ersetzt alle Aktionen).
    pub fn load_default(&self) -> Result<(), Error> {
        check(unsafe { (self.table.load_default)() })
    }
    /// Pro Frame nach input.state; ohne Gamepad `None`.
    pub fn update(&self, input: &Input<'_>, gamepads: Option<&Gamepads<'_>>, slot: u32) {
        let g = gamepads.map_or(std::ptr::null(), |g| g.table as *const _);
        unsafe { (self.table.update)(input.table, g, slot) }
    }
    pub fn value(&self, action: Action) -> f32 {
        unsafe { (self.table.value)(action.0) }
    }
    pub fn down(&self, action: Action) -> bool {
        unsafe { (self.table.down)(action.0) }
    }
    pub fn pressed(&self, action: Action) -> bool {
        unsafe { (self.table.pressed)(action.0) }
    }
    pub fn released(&self, action: Action) -> bool {
        unsafe { (self.table.released)(action.0) }
    }
    pub fn count(&self) -> u32 {
        unsafe { (self.table.count)() }
    }
    pub fn name(&self, action: Action) -> Option<String> {
        let p = unsafe { (self.table.name)(action.0) };
        if p.is_null() { None } else { Some(text(p)) }
    }
}

impl Context {
    /// Eingabezustand aus input.state, falls aktiv.
    pub fn input(&self) -> Option<Input<'_>> {
        self.table::<InputState>().map(|t| Input { table: t })
    }
    /// Gamepads aus input.gamepad, falls aktiv.
    pub fn gamepads(&self) -> Option<Gamepads<'_>> {
        self.table::<InputGamepad>().map(|t| Gamepads { table: t })
    }
    /// Aktionen aus input.actions, falls aktiv.
    pub fn actions(&self) -> Option<Actions<'_>> {
        self.table::<InputActions>().map(|t| Actions { table: t })
    }
}

/* ── audio.output, audio.mixer ──────────────────────────────────────────── */

pub struct AudioOutput;
impl Feature for AudioOutput {
    const NAME: &'static str = "audio.output";
    const VERSION: u32 = 1;
    type Table = sys::nhal_audio_output_v1;
}
pub struct AudioMixer;
impl Feature for AudioMixer {
    const NAME: &'static str = "audio.mixer";
    const VERSION: u32 = 1;
    type Table = sys::nhal_audio_mixer_v1;
}

/// Format, das das Gerät wirklich liefert.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AudioFormat {
    pub sample_rate: u32,
    pub channels: u32,
    pub frames_per_buffer: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AudioState {
    Stopped,
    Running,
    /// Gestartet, aber vom System angehalten (Web: Autoplay-Sperre).
    Suspended,
}

type RenderFn = Box<dyn FnMut(&mut [f32], u32) + Send + 'static>;

unsafe extern "C" fn render_tramp(user: *mut std::ffi::c_void, samples: *mut f32, frames: u32, channels: u32) {
    let f = unsafe { &mut *user.cast::<RenderFn>() };
    let out = unsafe { std::slice::from_raw_parts_mut(samples, frames as usize * channels as usize) };
    /* Ein Panic darf nicht über die C-Grenze laufen: dann Stille. */
    if std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(out, channels))).is_err() {
        out.fill(0.0);
    }
}

/// Audioausgabe aus audio.output.
#[derive(Clone, Copy)]
pub struct AudioOutputs<'a> {
    table: &'a sys::nhal_audio_output_v1,
}

impl<'a> AudioOutputs<'a> {
    /// Öffnet das Standardgerät (0 = Wert des Geräts). `render(samples, channels)` läuft auf dem
    /// Audio-Thread und füllt verschränkte Samples; es darf nicht blockieren. `Code::Unavailable` = kein Gerät.
    pub fn open<F: FnMut(&mut [f32], u32) + Send + 'static>(
        &self,
        sample_rate: u32,
        channels: u32,
        frames_per_buffer: u32,
        render: F,
    ) -> Result<(OutputStream<'a>, AudioFormat), Error> {
        let user: Box<RenderFn> = Box::new(Box::new(render));
        let user = Box::into_raw(user);
        let cfg = sys::nhal_audio_config { sample_rate, channels, frames_per_buffer, render: Some(render_tramp), user: user.cast() };
        let mut raw = std::ptr::null_mut();
        let mut fmt = sys::nhal_audio_format::default();
        if let Err(e) = check(unsafe { (self.table.open)(&cfg, &mut raw, &mut fmt) }) {
            drop(unsafe { Box::from_raw(user) });
            return Err(e);
        }
        Ok((
            OutputStream { table: self.table, raw, user },
            AudioFormat { sample_rate: fmt.sample_rate, channels: fmt.channels, frames_per_buffer: fmt.frames_per_buffer },
        ))
    }
}

/// Offener Ausgabestrom; `Drop` schließt ihn und gibt danach die Render-Funktion frei.
pub struct OutputStream<'a> {
    table: &'a sys::nhal_audio_output_v1,
    raw: *mut sys::nhal_audio_out_stream,
    user: *mut RenderFn,
}

impl OutputStream<'_> {
    pub fn start(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.start)(self.raw) })
    }
    pub fn stop(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.stop)(self.raw) })
    }
    pub fn state(&self) -> AudioState {
        match unsafe { (self.table.state)(self.raw) } {
            1 => AudioState::Running,
            2 => AudioState::Suspended,
            _ => AudioState::Stopped,
        }
    }
    /// Gelieferte Frames (zum Synchronisieren).
    pub fn frames_rendered(&self) -> u64 {
        unsafe { (self.table.frames_rendered)(self.raw) }
    }
}

impl Drop for OutputStream<'_> {
    fn drop(&mut self) {
        unsafe {
            (self.table.close)(self.raw); /* danach ruft niemand mehr render */
            drop(Box::from_raw(self.user));
        }
    }
}

/* ── audio.input ────────────────────────────────────────────────────────── */

pub struct AudioInput;
impl Feature for AudioInput {
    const NAME: &'static str = "audio.input";
    const VERSION: u32 = 1;
    type Table = sys::nhal_audio_input_v1;
}

/// Darf die App das Mikrofon benutzen?
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MicPermission {
    /// Noch nicht entschieden: `request_permission` rufen und später neu fragen.
    Pending,
    Granted,
    Denied,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CaptureState {
    Stopped,
    /// Gestartet, das System öffnet das Gerät noch (Web).
    Starting,
    Running,
    /// Gerät weg oder vom System beendet: Aufnahme neu öffnen.
    Lost,
}

/// Ein Aufnahmegerät; `id` geht an `AudioInputs::open`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct InputDevice {
    pub id: String,
    pub name: String,
    pub is_default: bool,
}

/// Wünsche für die Aufnahme; 0 = 48000 Hz, Mono, eine Sekunde Puffer; `device` None = Standardgerät.
#[derive(Clone, Debug, Default)]
pub struct CaptureOptions {
    pub sample_rate: u32,
    pub channels: u32,
    pub buffer_frames: u32,
    pub device: Option<String>,
}

/// Format, das die Aufnahme wirklich liefert.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CaptureFormat {
    pub sample_rate: u32,
    pub channels: u32,
    pub buffer_frames: u32,
}

/// Mikrofonaufnahme aus audio.input.
#[derive(Clone, Copy)]
pub struct AudioInputs<'a> {
    table: &'a sys::nhal_audio_input_v1,
}

impl<'a> AudioInputs<'a> {
    pub fn permission(&self) -> MicPermission {
        match unsafe { (self.table.permission)() } {
            0 => MicPermission::Pending,
            1 => MicPermission::Granted,
            _ => MicPermission::Denied,
        }
    }
    /// Fragt den Nutzer, wenn nötig; kehrt sofort zurück, die Antwort zeigt `permission`.
    pub fn request_permission(&self) -> Result<(), Error> {
        check(unsafe { (self.table.request_permission)() })
    }
    pub fn devices(&self) -> Result<Vec<InputDevice>, Error> {
        let mut n = 0u32;
        check(unsafe { (self.table.devices)(std::ptr::null_mut(), 0, &mut n) })?;
        let mut raw: Vec<sys::nhal_audio_input_device> = Vec::with_capacity(n as usize);
        let cap = n;
        check(unsafe { (self.table.devices)(raw.as_mut_ptr(), cap, &mut n) })?;
        unsafe { raw.set_len(n.min(cap) as usize) }; /* so viele hat NHAL ausgefüllt */
        let text = |t: &[c_char; 256]| unsafe { CStr::from_ptr(t.as_ptr()) }.to_string_lossy().into_owned();
        Ok(raw.iter().map(|d| InputDevice { id: text(&d.id), name: text(&d.name), is_default: d.is_default }).collect())
    }
    /// Öffnet ein Gerät, ohne schon aufzunehmen. `Code::Unavailable` = kein Gerät, `Code::NotFound` = unbekannte ID.
    pub fn open(&self, o: &CaptureOptions) -> Result<(Capture<'a>, CaptureFormat), Error> {
        let id = o.device.as_deref().map(std::ffi::CString::new).transpose().map_err(|_| Error {
            code: Code::InvalidArgument,
            feature: Some(AudioInput::NAME.to_string()),
            reason: "Geräte-ID enthält ein Nullbyte".to_string(),
        })?;
        let cfg = sys::nhal_audio_input_config {
            struct_size: std::mem::size_of::<sys::nhal_audio_input_config>() as u32,
            sample_rate: o.sample_rate,
            channels: o.channels,
            buffer_frames: o.buffer_frames,
            device_id: id.as_ref().map_or(std::ptr::null(), |s| s.as_ptr()),
        };
        let mut raw = std::ptr::null_mut();
        let mut f = sys::nhal_audio_input_format::default();
        check(unsafe { (self.table.open)(&cfg, &mut raw, &mut f) })?;
        Ok((
            Capture { table: self.table, raw, channels: f.channels },
            CaptureFormat { sample_rate: f.sample_rate, channels: f.channels, buffer_frames: f.buffer_frames },
        ))
    }
}

/// Offene Aufnahme; `Drop` schließt sie.
pub struct Capture<'a> {
    table: &'a sys::nhal_audio_input_v1,
    raw: *mut sys::nhal_audio_capture,
    channels: u32,
}

impl Capture<'_> {
    /// Nimmt nur mit Erlaubnis auf: offen = `Code::Busy`, abgelehnt = `Code::Unavailable`.
    pub fn start(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.start)(self.raw) })
    }
    pub fn stop(&mut self) -> Result<(), Error> {
        check(unsafe { (self.table.stop)(self.raw) })
    }
    pub fn state(&self) -> CaptureState {
        match unsafe { (self.table.state)(self.raw) } {
            1 => CaptureState::Starting,
            2 => CaptureState::Running,
            3 => CaptureState::Lost,
            _ => CaptureState::Stopped,
        }
    }
    /// Frames, die `read` sofort liefert.
    pub fn available(&self) -> u32 {
        unsafe { (self.table.available)(self.raw) }
    }
    /// Holt verschränkte Samples ab, ohne zu warten; liefert die Zahl der Frames (Samples / Kanäle).
    pub fn read(&mut self, out: &mut [f32]) -> usize {
        let frames = (out.len() / self.channels as usize).min(u32::MAX as usize) as u32;
        unsafe { (self.table.read)(self.raw, out.as_mut_ptr(), frames) as usize }
    }
    /// Seit `start` verlorene Frames, weil zu langsam gelesen wurde.
    pub fn dropped(&self) -> u64 {
        unsafe { (self.table.dropped)(self.raw) }
    }
}

impl Drop for Capture<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) }
    }
}

/// PCM-Sound für den Mischer: verschränkte Samples, Kanäle, Rate.
#[derive(Clone, Debug)]
pub struct Sound {
    pub samples: std::sync::Arc<[f32]>,
    pub channels: u32,
    pub sample_rate: u32,
}

/// Wie eine Stimme spielt.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlayOptions {
    pub bus: u32,
    /// Linear, 1 = unverändert.
    pub volume: f32,
    /// −1 links … 0 Mitte … 1 rechts.
    pub pan: f32,
    /// 1 = Originaltonhöhe, 2 = eine Oktave höher.
    pub pitch: f32,
    pub looping: bool,
}

impl Default for PlayOptions {
    fn default() -> Self {
        PlayOptions { bus: 0, volume: 1.0, pan: 0.0, pitch: 1.0, looping: false }
    }
}

impl PlayOptions {
    fn raw(&self) -> sys::nhal_audio_play_desc {
        sys::nhal_audio_play_desc { bus: self.bus, volume: self.volume, pan: self.pan, pitch: self.pitch, loop_: self.looping }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BusFilter {
    None,
    Lowpass,
    Highpass,
}

/// Stimme im Mischer (0 = keine).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Voice(pub u32);

/// Gemeinsamer Kern: der C-Mischer und alles, was er noch lesen könnte.
/// Erst wenn Steuerseite und alle Renderer weg sind, wird er zerstört.
struct MixerCore {
    table: *const sys::nhal_audio_mixer_v1,
    raw: *mut sys::nhal_audio_mixer,
    /* Nur der Steuer-Thread fasst das an; render() liest die Samples direkt. */
    keep: std::sync::Mutex<Vec<(u32, std::sync::Arc<[f32]>)>>,
    streams: std::sync::Mutex<Vec<(u32, std::collections::VecDeque<Vec<f32>>, u32)>>,
}

/* Der C-Mischer ist für genau das gebaut: render() auf dem Audio-Thread,
 * alles andere auf einem Steuer-Thread, dazwischen eine Schlange ohne Sperren. */
unsafe impl Send for MixerCore {}
unsafe impl Sync for MixerCore {}

impl Drop for MixerCore {
    fn drop(&mut self) {
        unsafe { ((*self.table).destroy)(self.raw) };
    }
}

/// Steuerseite des Mischers (ein Thread). `renderer()` liefert die Seite für den Audio-Thread.
pub struct Mixer {
    core: std::sync::Arc<MixerCore>,
    channels: u32,
    _not_sync: PhantomData<std::cell::Cell<()>>,
}

/// Render-Seite des Mischers für den Audio-Thread (z. B. in `AudioOutputs::open`).
pub struct MixerRenderer {
    core: std::sync::Arc<MixerCore>,
    channels: u32,
}

impl MixerRenderer {
    /// Überschreibt `out` (Länge = Frames × Kanäle des Mischers).
    pub fn render(&mut self, out: &mut [f32]) {
        let frames = out.len() / self.channels.max(1) as usize;
        unsafe { ((*self.core.table).render)(self.core.raw, out.as_mut_ptr(), frames as u32) };
    }
}

/// Mischer aus audio.mixer.
#[derive(Clone, Copy)]
pub struct Mixers<'a> {
    table: &'a sys::nhal_audio_mixer_v1,
}

impl Mixers<'_> {
    /// Mischer für `sample_rate` und `channels`; max_voices 0 = 64, buses 0 = nur Master.
    /// Der Mischer darf den Kontext nicht überleben.
    pub fn create(&self, sample_rate: u32, channels: u32, max_voices: u32, buses: u32) -> Result<Mixer, Error> {
        let d = sys::nhal_audio_mixer_desc { sample_rate, channels, max_voices, buses };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.create)(&d, &mut raw) })?;
        Ok(Mixer {
            core: std::sync::Arc::new(MixerCore {
                table: self.table,
                raw,
                keep: Default::default(),
                streams: Default::default(),
            }),
            channels,
            _not_sync: PhantomData,
        })
    }
}

impl Mixer {
    fn t(&self) -> &sys::nhal_audio_mixer_v1 {
        unsafe { &*self.core.table }
    }
    fn has_streams(&self) -> Result<(), Error> {
        let end = std::mem::offset_of!(sys::nhal_audio_mixer_v1, bus_set_reverb) + std::mem::size_of::<usize>();
        if (self.t().struct_size as usize) < end {
            return Err(missing(AudioMixer::NAME, "stream_play"));
        }
        Ok(())
    }
    /// Seite für den Audio-Thread.
    pub fn renderer(&self) -> MixerRenderer {
        MixerRenderer { core: self.core.clone(), channels: self.channels }
    }
    /// Gibt Sounds und Puffer frei, die keine Stimme mehr liest.
    fn prune(&self) {
        let t = self.t();
        self.core.keep.lock().unwrap().retain(|(v, _)| unsafe { (t.voice_playing)(self.core.raw, *v) });
        self.core.streams.lock().unwrap().retain_mut(|(v, bufs, done)| {
            if !unsafe { (t.voice_playing)(self.core.raw, *v) } {
                return false;
            }
            let played = unsafe { (t.stream_played)(self.core.raw, *v) };
            while *done < played && !bufs.is_empty() {
                bufs.pop_front();
                *done += 1;
            }
            true
        });
    }
    pub fn play(&self, sound: &Sound, opts: &PlayOptions) -> Result<Voice, Error> {
        self.prune();
        let frames = sound.samples.len() / sound.channels.max(1) as usize;
        let s = sys::nhal_audio_sound {
            samples: sound.samples.as_ptr(),
            frames: frames as u32,
            channels: sound.channels,
            sample_rate: sound.sample_rate,
        };
        let mut v = 0u32;
        check(unsafe { (self.t().play)(self.core.raw, &s, &opts.raw(), &mut v) })?;
        self.core.keep.lock().unwrap().push((v, sound.samples.clone()));
        Ok(Voice(v))
    }
    pub fn stop(&self, voice: Voice) -> Result<(), Error> {
        check(unsafe { (self.t().voice_stop)(self.core.raw, voice.0) })
    }
    pub fn set(&self, voice: Voice, volume: f32, pan: f32, pitch: f32) -> Result<(), Error> {
        check(unsafe { (self.t().voice_set)(self.core.raw, voice.0, volume, pan, pitch) })
    }
    /// false, sobald die Stimme fertig, gestoppt oder unbekannt ist.
    pub fn playing(&self, voice: Voice) -> bool {
        unsafe { (self.t().voice_playing)(self.core.raw, voice.0) }
    }
    pub fn voices_active(&self) -> u32 {
        unsafe { (self.t().voices_active)(self.core.raw) }
    }
    pub fn bus_volume(&self, bus: u32, volume: f32) -> Result<(), Error> {
        check(unsafe { (self.t().bus_set_volume)(self.core.raw, bus, volume) })
    }
    /// cutoff in Hz (unter halber Rate), q > 0 (0,707 = ohne Überhöhung).
    pub fn bus_filter(&self, bus: u32, filter: BusFilter, cutoff: f32, q: f32) -> Result<(), Error> {
        let f = match filter {
            BusFilter::None => 0,
            BusFilter::Lowpass => 1,
            BusFilter::Highpass => 2,
        };
        check(unsafe { (self.t().bus_set_filter)(self.core.raw, bus, f, cutoff, q) })
    }
    /// parent < bus; Bus 0 hat keinen.
    pub fn bus_parent(&self, bus: u32, parent: u32) -> Result<(), Error> {
        check(unsafe { (self.t().bus_set_parent)(self.core.raw, bus, parent) })
    }
    /// Hall: room, damping, wet je 0..1; wet 0 = aus.
    pub fn bus_reverb(&self, bus: u32, room: f32, damping: f32, wet: f32) -> Result<(), Error> {
        self.has_streams()?;
        check(unsafe { (self.t().bus_set_reverb)(self.core.raw, bus, room, damping, wet) })
    }
    /// Stimme ohne festen Sound; Puffer kommen mit `stream_queue` (looping muss false sein).
    pub fn stream_play(&self, channels: u32, sample_rate: u32, opts: &PlayOptions) -> Result<Voice, Error> {
        self.has_streams()?;
        self.prune();
        let mut v = 0u32;
        check(unsafe { (self.t().stream_play)(self.core.raw, channels, sample_rate, &opts.raw(), &mut v) })?;
        self.core.streams.lock().unwrap().push((v, Default::default(), 0));
        Ok(Voice(v))
    }
    /// Hängt einen Puffer an (verschränkt); NHAL hält ihn, bis er gespielt ist. `Code::Busy` = Schlange voll.
    pub fn stream_queue(&self, voice: Voice, samples: Vec<f32>, channels: u32) -> Result<(), Error> {
        self.has_streams()?;
        self.prune();
        let frames = samples.len() / channels.max(1) as usize;
        check(unsafe { (self.t().stream_queue)(self.core.raw, voice.0, samples.as_ptr(), frames as u32) })?;
        let mut st = self.core.streams.lock().unwrap();
        if let Some((_, bufs, _)) = st.iter_mut().find(|(v, _, _)| *v == voice.0) {
            bufs.push_back(samples); /* Vec bewegen ändert den Heap-Zeiger nicht */
        }
        Ok(())
    }
    /// Zahl der fertig gespielten Puffer seit stream_play.
    pub fn stream_played(&self, voice: Voice) -> u32 {
        if self.has_streams().is_err() {
            return 0;
        }
        unsafe { (self.t().stream_played)(self.core.raw, voice.0) }
    }
}

impl Context {
    /// Audioausgabe aus audio.output, falls aktiv.
    pub fn audio_outputs(&self) -> Option<AudioOutputs<'_>> {
        self.table::<AudioOutput>().map(|t| AudioOutputs { table: t })
    }
    /// Mikrofonaufnahme aus audio.input, falls aktiv.
    pub fn audio_inputs(&self) -> Option<AudioInputs<'_>> {
        self.table::<AudioInput>().map(|t| AudioInputs { table: t })
    }
    /// Mischer aus audio.mixer, falls aktiv.
    pub fn mixers(&self) -> Option<Mixers<'_>> {
        self.table::<AudioMixer>().map(|t| Mixers { table: t })
    }
}

/* ── gfx.device (erste Stufe: Compute-Weg) ───────────────────────────────── */

pub struct GfxDevice;
impl Feature for GfxDevice {
    const NAME: &'static str = "gfx.device";
    const VERSION: u32 = 2;
    type Table = sys::nhal_gfx_device_v2;
}

/// Shader-Sprache, die das Backend braucht.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ShaderLanguage {
    Msl,
    Wgsl,
    Glsl,
    Hlsl,
    Other(i32),
}

/// Angaben zum GPU-Gerät.
#[derive(Clone, Debug, PartialEq)]
pub struct GpuInfo {
    /// "metal", "webgpu", "vulkan", "d3d12"
    pub backend: String,
    pub device_name: String,
    pub shader_language: ShaderLanguage,
    pub unified_memory: bool,
    /// HOST_VISIBLE-Puffer möglich
    pub persistent_mapping: bool,
    pub blocking_wait: bool,
    /// Zeitstempel-Abfragen vorhanden
    pub timestamp_queries: bool,
    /// first_instance != 0 in Indirect-Draws
    pub indirect_first_instance: bool,
    /// Nanosekunden pro Zeitstempel-Tick
    pub timestamp_period: f64,
    pub max_texture_size: u32,
    pub max_buffer_size: u64,
    /// Farbziele je Pass (höchstens 8)
    pub max_color_targets: u32,
    /// Bytes aller Farbziele je Pixel (WebGPU-Regel, Apple ab A11 64)
    pub max_color_bytes_per_sample: u32,
    pub max_sampled_textures_per_stage: u32,
    pub max_samplers_per_stage: u32,
    pub max_storage_buffers_per_stage: u32,
    pub max_uniform_buffers_per_stage: u32,
}

/// Was ein Format auf dem Gerät kann (Bits wie NHAL_GFX_FORMAT_SUPPORT_*, siehe `Gpu::format_support`).
pub mod format_support {
    pub const SAMPLED: u32 = 1 << 0;
    pub const FILTER: u32 = 1 << 1;
    pub const RENDER_TARGET: u32 = 1 << 2;
    pub const BLEND: u32 = 1 << 3;
    pub const STORAGE: u32 = 1 << 4;
}

/// Quelltexte eines Shader-Moduls; das Backend nimmt seine Sprache (siehe `GpuInfo::shader_language`).
#[derive(Clone, Debug, Default)]
pub struct ShaderSource {
    pub msl: Option<String>,
    pub wgsl: Option<String>,
    pub hlsl: Option<String>,
    /// Vulkan-GLSL ohne #version (siehe gfx/device.h).
    pub glsl: Option<String>,
    /// Vulkan: fertiges SPIR-V statt GLSL.
    pub spirv: Option<Vec<u8>>,
}

impl ShaderSource {
    /// Lädt die Ausgaben von `./nhal shader --files-out DIR`: `<name>.metal`, `.hlsl`, `.spv`, `.wgsl`.
    /// Fehlende Dateien bleiben `None` (etwa WGSL bei Mesh-Shadern); ganz ohne Datei kommt ein Fehler.
    pub fn from_files(dir: impl AsRef<std::path::Path>, name: &str) -> std::io::Result<ShaderSource> {
        let d = dir.as_ref();
        let text = |ext: &str| std::fs::read_to_string(d.join(format!("{name}.{ext}"))).ok();
        let s = ShaderSource {
            msl: text("metal"),
            wgsl: text("wgsl"),
            hlsl: text("hlsl"),
            glsl: None,
            spirv: std::fs::read(d.join(format!("{name}.spv"))).ok(),
        };
        if s.msl.is_none() && s.wgsl.is_none() && s.hlsl.is_none() && s.spirv.is_none() {
            return Err(std::io::Error::new(std::io::ErrorKind::NotFound, format!("keine Shader-Dateien {name}.* in {}", d.display())));
        }
        Ok(s)
    }
}

/// Puffer-Verwendung (Bits wie NHAL_GFX_BUFFER_*).
pub mod buffer_usage {
    pub const VERTEX: u32 = 1 << 0;
    pub const INDEX: u32 = 1 << 1;
    pub const UNIFORM: u32 = 1 << 2;
    pub const STORAGE: u32 = 1 << 3;
    pub const COPY_SRC: u32 = 1 << 4;
    pub const COPY_DST: u32 = 1 << 5;
    /// nur mit `GpuInfo::persistent_mapping`
    pub const HOST_VISIBLE: u32 = 1 << 6;
    pub const INDIRECT: u32 = 1 << 7;
    pub const QUERY_RESOLVE: u32 = 1 << 8;
}

/// Art einer Slot-Bindung.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BindingKind {
    UniformBuffer,
    /// Lesen und schreiben.
    StorageBuffer,
    ReadStorageBuffer,
    /// float, 2D
    SampledTexture,
    Sampler,
    /// float, 2D-Array
    SampledTextureArray,
    SampledTextureCube,
    /// nur schreiben, 2D, mit Format
    StorageTexture(Format),
    /// Tiefentextur mit Usage SAMPLED
    DepthTexture,
    /// Sampler mit Vergleich (`SamplerDesc::compare`)
    ComparisonSampler,
    /// TLAS aus gfx.raytracing (`Raytracing::set_tlas*`)
    AccelerationStructure,
}

impl BindingKind {
    fn raw(self) -> c_int {
        match self {
            BindingKind::UniformBuffer => sys::NHAL_GFX_BIND_UNIFORM_BUFFER,
            BindingKind::StorageBuffer => sys::NHAL_GFX_BIND_STORAGE_BUFFER,
            BindingKind::ReadStorageBuffer => sys::NHAL_GFX_BIND_READ_STORAGE_BUFFER,
            BindingKind::SampledTexture | BindingKind::SampledTextureArray | BindingKind::SampledTextureCube => 4,
            BindingKind::StorageTexture(_) => 5,
            BindingKind::Sampler => 6,
            BindingKind::DepthTexture => 8,
            BindingKind::ComparisonSampler => 9,
            BindingKind::AccelerationStructure => 7,
        }
    }
    fn desc(self, slot: u32, stages: u32) -> sys::nhal_gfx_binding_desc {
        sys::nhal_gfx_binding_desc {
            slot,
            kind: self.raw(),
            stages,
            storage_format: if let BindingKind::StorageTexture(f) = self { f as c_int } else { 0 },
            dimension: match self {
                BindingKind::SampledTextureArray => 2,
                BindingKind::SampledTextureCube => 3,
                _ => 0,
            },
        }
    }
}

/// Gemeinsamer Zustand: letzte abgeschickte Seriennummer (zum Warten vor dem Freigeben).
struct GpuShared {
    table: *const sys::nhal_gfx_device_v2,
    last_serial: std::cell::Cell<u64>,
}

impl GpuShared {
    fn t(&self) -> &sys::nhal_gfx_device_v2 {
        unsafe { &*self.table }
    }
    /// Vor dem Freigeben: alle abgeschickte Arbeit abwarten (gleiches Verhalten auf allen Backends).
    fn settle(&self) {
        let s = self.last_serial.get();
        if s != 0 && unsafe { (self.t().completed)() } < s {
            unsafe { (self.t().wait)(s, u64::MAX) };
        }
    }
}

/// GPU-Gerät aus gfx.device (Compute-Weg). Ein Gerät pro Kontext, nur aus einem Thread.
pub struct Gpu<'a> {
    shared: std::rc::Rc<GpuShared>,
    _ctx: PhantomData<&'a Context>,
}

impl<'a> Gpu<'a> {
    fn t(&self) -> &sys::nhal_gfx_device_v2 {
        self.shared.t()
    }
    /// Pollt, bis das Gerät bereit ist (im Web kommt es asynchron).
    pub fn wait_ready(&self, timeout: std::time::Duration) -> Result<(), Error> {
        let start = std::time::Instant::now();
        loop {
            unsafe { (self.t().poll)() };
            let s = unsafe { (self.t().ready)() };
            if s.code != sys::NHAL_ERR_BUSY {
                return check(s);
            }
            if start.elapsed() >= timeout {
                return check(s);
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }
    pub fn info(&self) -> GpuInfo {
        let mut i: sys::nhal_gfx_info = unsafe { std::mem::zeroed() };
        unsafe { (self.t().info)(&mut i) };
        let lang = match i.shader_language {
            1 => ShaderLanguage::Msl,
            2 => ShaderLanguage::Wgsl,
            3 => ShaderLanguage::Glsl,
            4 => ShaderLanguage::Hlsl,
            v => ShaderLanguage::Other(v),
        };
        i.device_name[127] = 0;
        GpuInfo {
            backend: if i.backend.is_null() { String::new() } else { text(i.backend) },
            device_name: text(i.device_name.as_ptr()),
            shader_language: lang,
            unified_memory: i.unified_memory,
            persistent_mapping: i.persistent_mapping,
            blocking_wait: i.blocking_wait,
            timestamp_queries: i.timestamp_queries,
            indirect_first_instance: i.indirect_first_instance,
            timestamp_period: i.timestamp_period,
            max_texture_size: i.max_texture_size,
            max_buffer_size: i.max_buffer_size,
            max_color_targets: i.max_color_targets,
            max_color_bytes_per_sample: i.max_color_bytes_per_sample,
            max_sampled_textures_per_stage: i.max_sampled_textures_per_stage,
            max_samplers_per_stage: i.max_samplers_per_stage,
            max_storage_buffers_per_stage: i.max_storage_buffers_per_stage,
            max_uniform_buffers_per_stage: i.max_uniform_buffers_per_stage,
        }
    }
    /// Älteste asynchrone Fehlermeldung, falls es eine gibt.
    pub fn take_error(&self) -> Option<String> {
        let mut buf = [0 as c_char; 512];
        unsafe { (self.t().take_error)(buf.as_mut_ptr(), buf.len()) }.then(|| text(buf.as_ptr()))
    }
    /// Puffer mit `size` Bytes (Vielfaches von 4); `initial` = None für Nullen, sonst genau `size` Bytes.
    pub fn buffer(&self, size: u64, usage: u32, initial: Option<&[u8]>) -> Result<Buffer<'a>, Error> {
        if let Some(d) = initial {
            if d.len() as u64 != size {
                return Err(Error {
                    code: Code::InvalidArgument,
                    feature: Some(GfxDevice::NAME.to_string()),
                    reason: "initial muss genau size Bytes haben".to_string(),
                });
            }
        }
        let desc = sys::nhal_gfx_buffer_desc { size, usage };
        let mut raw = std::ptr::null_mut();
        let init = initial.map_or(std::ptr::null(), |d| d.as_ptr().cast());
        check(unsafe { (self.t().buffer_create)(&desc, init, &mut raw) })?;
        Ok(Buffer { shared: self.shared.clone(), raw, size, owned: true, _ctx: PhantomData })
    }
    /// Bequem: Puffer aus f32-Werten.
    pub fn buffer_f32(&self, data: &[f32], usage: u32) -> Result<Buffer<'a>, Error> {
        let bytes: Vec<u8> = data.iter().flat_map(|v| v.to_le_bytes()).collect();
        self.buffer(bytes.len() as u64, usage, Some(&bytes))
    }
    pub fn shader(&self, src: &ShaderSource) -> Result<Shader<'a>, Error> {
        let c = |s: &Option<String>| s.as_deref().map(c_path).transpose();
        let (msl, wgsl, hlsl, glsl) = (c(&src.msl)?, c(&src.wgsl)?, c(&src.hlsl)?, c(&src.glsl)?);
        let p = |s: &Option<CString>| s.as_ref().map_or(std::ptr::null(), |s| s.as_ptr());
        let desc = sys::nhal_gfx_shader_desc {
            msl: p(&msl),
            wgsl: p(&wgsl),
            hlsl: p(&hlsl),
            spirv: src.spirv.as_ref().map_or(std::ptr::null(), |v| v.as_ptr().cast()),
            spirv_size: src.spirv.as_ref().map_or(0, |v| v.len()),
            glsl: p(&glsl),
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().shader_create)(&desc, &mut raw) })?;
        Ok(Shader { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }
    /// Compute-Pipeline mit Slot-Bindungen (slot, Art); `workgroup_size` muss zum Shader passen.
    pub fn compute_pipeline(
        &self,
        shader: &Shader<'_>,
        entry: &str,
        bindings: &[(u32, BindingKind)],
        constants_size: u32,
        workgroup_size: [u32; 3],
    ) -> Result<Pipeline<'a>, Error> {
        self.compute_pipeline_with_groups(shader, entry, bindings, [None, None, None], constants_size, workgroup_size)
    }

    /// Wie `compute_pipeline`, dazu Gruppen-Layouts für die Gruppen 0–2 (Slot-Bindungen liegen in Gruppe 0).
    pub fn compute_pipeline_with_groups(
        &self,
        shader: &Shader<'_>,
        entry: &str,
        bindings: &[(u32, BindingKind)],
        groups: [Option<&GroupLayout<'_>>; 3],
        constants_size: u32,
        workgroup_size: [u32; 3],
    ) -> Result<Pipeline<'a>, Error> {
        let layouts_keep: Vec<_> = groups.iter().flatten().map(|g| g.inner.clone()).collect();
        let e = c_path(entry)?;
        let b: Vec<sys::nhal_gfx_binding_desc> = bindings
            .iter()
            .map(|(slot, k)| k.desc(*slot, sys::NHAL_GFX_STAGE_COMPUTE))
            .collect();
        let desc = sys::nhal_gfx_compute_pipeline_desc {
            shader: shader.raw,
            entry: e.as_ptr(),
            binding_count: b.len() as u32,
            bindings: b.as_ptr(),
            groups: groups.map(|g| g.map_or(std::ptr::null(), |g| g.inner.raw.cast_const().cast())),
            constants_size,
            workgroup_size,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().compute_pipeline_create)(&desc, &mut raw) })?;
        Ok(Pipeline { shared: self.shared.clone(), raw, _layouts: layouts_keep, _ctx: PhantomData })
    }
    /// Neue Befehlsliste; Ressourcen, die sie benutzt, müssen sie überleben.
    pub fn commands<'r>(&self) -> Result<Commands<'r>, Error> {
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().commands_begin)(&mut raw) })?;
        Ok(Commands { shared: self.shared.clone(), raw, _res: PhantomData })
    }
    /// Höchste Seriennummer, bis zu der alle Arbeit fertig ist.
    pub fn completed(&self) -> u64 {
        unsafe { (self.t().completed)() }
    }
    /// Wartet bis zu `timeout_ns` auf `serial`; `Code::Busy` = noch nicht fertig.
    pub fn wait(&self, serial: u64, timeout_ns: u64) -> Result<(), Error> {
        check(unsafe { (self.t().wait)(serial, timeout_ns) })
    }
}

/// GPU-Puffer; `Drop` wartet die abgeschickte Arbeit ab und gibt ihn frei.
pub struct Buffer<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_buffer,
    size: u64,
    /// false = Block eines Heaps oder Rings (gehört dem Allokator)
    owned: bool,
    _ctx: PhantomData<&'a Context>,
}

struct ReadState {
    done: bool,
    code: c_int,
}

unsafe extern "C" fn read_done(user: *mut std::ffi::c_void, s: sys::nhal_status) {
    let st = unsafe { &mut *user.cast::<ReadState>() };
    st.done = true;
    st.code = s.code;
}

impl Buffer<'_> {
    pub fn size(&self) -> u64 {
        self.size
    }
    /// Wirkt vor allen danach abgeschickten Befehlslisten (Usage COPY_DST).
    pub fn write(&self, offset: u64, data: &[u8]) -> Result<(), Error> {
        check(unsafe { (self.shared.t().buffer_write)(self.raw, offset, data.as_ptr().cast(), data.len() as u64) })
    }
    /// Liest nach aller bisher abgeschickten Arbeit (Usage COPY_SRC); blockiert bis dahin.
    pub fn read(&self, offset: u64, size: u64) -> Result<Vec<u8>, Error> {
        let mut out = vec![0u8; size as usize];
        let mut st = ReadState { done: false, code: 0 };
        let t = self.shared.t();
        check(unsafe {
            (t.buffer_read)(self.raw, offset, size, out.as_mut_ptr().cast(), Some(read_done), (&mut st as *mut ReadState).cast())
        })?;
        /* Die Meldung kommt aus poll(); so lange abfragen. */
        while !st.done {
            unsafe { (t.poll)() };
            if !st.done {
                std::thread::sleep(std::time::Duration::from_micros(200));
            }
        }
        if st.code != 0 {
            return Err(Error {
                code: Code::from_raw(st.code),
                feature: Some(GfxDevice::NAME.to_string()),
                reason: "buffer_read fehlgeschlagen".to_string(),
            });
        }
        Ok(out)
    }
    /// Bequem: ganzen Puffer als f32 lesen.
    pub fn read_f32(&self) -> Result<Vec<f32>, Error> {
        let b = self.read(0, self.size)?;
        Ok(b.chunks_exact(4).map(|c| f32::from_le_bytes([c[0], c[1], c[2], c[3]])).collect())
    }
}

impl Drop for Buffer<'_> {
    fn drop(&mut self) {
        if self.owned {
            self.shared.settle();
            unsafe { (self.shared.t().buffer_destroy)(self.raw) };
        }
    }
}

/// Shader-Modul.
pub struct Shader<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_shader,
    _ctx: PhantomData<&'a Context>,
}

impl Drop for Shader<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().shader_destroy)(self.raw) };
    }
}

/// Pipeline (hier: Compute).
pub struct Pipeline<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_pipeline,
    _layouts: Vec<std::rc::Rc<LayoutInner>>,
    _ctx: PhantomData<&'a Context>,
}

impl Drop for Pipeline<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().pipeline_destroy)(self.raw) };
    }
}

/// Befehlsliste; `submit` schickt sie ab. Ohne submit schickt `Drop` sie leer bzw. wie aufgezeichnet ab,
/// weil NHAL keine Liste verwerfen kann.
pub struct Commands<'r> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_commands,
    _res: PhantomData<&'r ()>,
}

impl<'r> Commands<'r> {
    /// Compute-Pass; höchstens einer gleichzeitig (der Pass leiht die Liste).
    pub fn compute_pass(&mut self) -> Result<ComputePass<'_, 'r>, Error> {
        self.compute_pass_ex(None, false)
    }

    /// Compute-Pass mit Zeitstempeln (Set, Index Anfang, Index Ende) und/oder manuellen Barrieren.
    pub fn compute_pass_ex(&mut self, timestamps: Option<(&'r QuerySet<'_>, u32, u32)>, manual_barriers: bool) -> Result<ComputePass<'_, 'r>, Error> {
        let d = sys::nhal_gfx_compute_pass_desc {
            ts_set: timestamps.map_or(std::ptr::null_mut(), |t| t.0.raw),
            ts_begin: timestamps.map_or(0, |t| t.1),
            ts_end: timestamps.map_or(0, |t| t.2),
            manual_barriers,
        };
        let p = unsafe { (self.shared.t().compute_pass_begin)(self.raw, (&d as *const sys::nhal_gfx_compute_pass_desc).cast()) };
        if p.is_null() {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(GfxDevice::NAME.to_string()),
                reason: "compute_pass_begin fehlgeschlagen (Grund kommt beim submit)".to_string(),
            });
        }
        Ok(ComputePass { shared: &self.shared, raw: p, _res: PhantomData })
    }
    pub fn copy_buffer(&mut self, src: &'r Buffer<'_>, src_offset: u64, dst: &'r Buffer<'_>, dst_offset: u64, size: u64) {
        unsafe { (self.shared.t().commands_copy_buffer)(self.raw, src.raw, src_offset, dst.raw, dst_offset, size) }
    }
    /// Schickt ab; liefert die Seriennummer.
    pub fn submit(mut self) -> Result<u64, Error> {
        let raw = std::mem::replace(&mut self.raw, std::ptr::null_mut());
        let mut serial = 0u64;
        check(unsafe { (self.shared.t().commands_submit)(raw, &mut serial) })?;
        self.shared.last_serial.set(serial);
        Ok(serial)
    }
}

impl Drop for Commands<'_> {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            let mut serial = 0u64;
            unsafe { (self.shared.t().commands_submit)(self.raw, &mut serial) };
            if serial != 0 {
                self.shared.last_serial.set(serial);
            }
        }
    }
}

/// Offener Compute-Pass; `Drop` beendet ihn.
pub struct ComputePass<'c, 'r> {
    shared: &'c GpuShared,
    raw: *mut sys::nhal_gfx_pass,
    _res: PhantomData<&'r ()>,
}

impl<'r> ComputePass<'_, 'r> {
    pub fn set_pipeline(&mut self, pipeline: &'r Pipeline<'_>) {
        unsafe { (self.shared.t().pass_set_pipeline)(self.raw, pipeline.raw) }
    }
    /// size 0 = bis zum Ende des Puffers.
    pub fn set_buffer(&mut self, slot: u32, buffer: &'r Buffer<'_>, offset: u64, size: u64) {
        unsafe { (self.shared.t().pass_set_buffer)(self.raw, slot, buffer.raw, offset, size) }
    }
    /// Push-Konstanten (Vielfaches von 4 Bytes, höchstens 128).
    pub fn set_constants(&mut self, data: &[u8]) {
        unsafe { (self.shared.t().pass_set_constants)(self.raw, data.as_ptr().cast(), data.len() as u32) }
    }
    /// Gruppe 0–2; bleibt über Pipeline-Wechsel gesetzt.
    pub fn set_group(&mut self, index: u32, group: &'r Group<'_, '_>) {
        unsafe { (self.shared.t().pass_set_group)(self.raw, index, group.raw) }
    }
    pub fn dispatch(&mut self, x: u32, y: u32, z: u32) {
        unsafe { (self.shared.t().pass_dispatch)(self.raw, x, y, z) }
    }
    /// Argumente {x, y, z} als u32 ab offset (Usage INDIRECT).
    pub fn dispatch_indirect(&mut self, args: &'r Buffer<'_>, offset: u64) {
        unsafe { (self.shared.t().pass_dispatch_indirect)(self.raw, args.raw, offset) }
    }
    /// Nur mit `manual_barriers`: Schreibzugriffe davor sind danach sichtbar.
    pub fn barrier(&mut self) {
        unsafe { (self.shared.t().pass_barrier)(self.raw) }
    }
}

impl Drop for ComputePass<'_, '_> {
    fn drop(&mut self) {
        unsafe { (self.shared.t().pass_end)(self.raw) };
    }
}

impl Context {
    /// GPU-Gerät aus gfx.device, falls aktiv. Mehrere Aufrufe teilen sich kein Warten-Wissen;
    /// am besten einmal holen und weiterreichen.
    pub fn gpu(&self) -> Option<Gpu<'_>> {
        self.table::<GfxDevice>().map(|t| Gpu {
            shared: std::rc::Rc::new(GpuShared { table: t, last_serial: std::cell::Cell::new(0) }),
            _ctx: PhantomData,
        })
    }
}

/* ── compute.tensor_gpu ──────────────────────────────────────────────────── */

pub struct TensorGpu;
impl Feature for TensorGpu {
    const NAME: &'static str = "compute.tensor_gpu";
    const VERSION: u32 = 1;
    type Table = sys::nhal_compute_tensor_gpu_v1;
}

/// Tensor-Rechnen auf der GPU über ein `Gpu`. Rechenarten werden in eine Befehlsliste
/// aufgezeichnet; Ziel und Quelle müssen verschiedene Tensoren sein.
pub struct GpuTensors<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_compute_tensor_gpu_v1,
    raw: sys::TgCtx,
}

/// float32-Tensor im GPU-Speicher; `Drop` wartet die abgeschickte Arbeit ab.
pub struct GpuTensor<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_compute_tensor_gpu_v1,
    raw: sys::TgT,
    shape: Vec<u32>,
}

impl<'a> GpuTensors<'a> {
    fn has(&self, offset: usize) -> Result<(), Error> {
        if self.table.struct_size as usize >= offset + std::mem::size_of::<usize>() {
            Ok(())
        } else {
            Err(missing(TensorGpu::NAME, "Diese Rechenart"))
        }
    }
    /// Tensor mit Form `shape` (Rang 1–4); `init` = None für Nullen, sonst genau so viele Werte.
    pub fn tensor(&self, shape: &[u32], init: Option<&[f32]>) -> Result<GpuTensor<'a>, Error> {
        let count: u64 = shape.iter().map(|&d| d as u64).product();
        if shape.is_empty() || shape.len() > 4 || init.is_some_and(|d| d.len() as u64 != count) {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(TensorGpu::NAME.to_string()),
                reason: "Rang 1–4 und init mit genau so vielen Werten wie die Form".to_string(),
            });
        }
        let mut s = [0u32; 4];
        s[..shape.len()].copy_from_slice(shape);
        let mut raw = std::ptr::null_mut();
        let i = init.map_or(std::ptr::null(), |d| d.as_ptr());
        check(unsafe { (self.table.tensor_create)(self.raw, shape.len() as u32, s.as_ptr(), i, &mut raw) })?;
        Ok(GpuTensor { shared: self.shared.clone(), table: self.table, raw, shape: shape.to_vec() })
    }
    /// out = a · b (Matrizen, Rang 2 oder gestapelt); transpose_* wie in tensor_basic.
    pub fn matmul<'r>(
        &self,
        c: &mut Commands<'r>,
        a: &'r GpuTensor<'_>,
        b: &'r GpuTensor<'_>,
        out: &'r GpuTensor<'_>,
        transpose_a: bool,
        transpose_b: bool,
    ) -> Result<(), Error> {
        let f = (if transpose_a { sys::NHAL_TENSOR_TRANSPOSE_A } else { 0 })
            | (if transpose_b { sys::NHAL_TENSOR_TRANSPOSE_B } else { 0 });
        check(unsafe { (self.table.matmul)(self.raw, c.raw, a.raw, b.raw, out.raw, f) })
    }
    fn bin<'r>(&self, f: sys::TgBinary, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, b: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        check(unsafe { f(self.raw, c.raw, a.raw, b.raw, out.raw) })
    }
    fn un<'r>(&self, f: sys::TgUnary, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        check(unsafe { f(self.raw, c.raw, a.raw, out.raw) })
    }
    /// Elementweise mit Broadcast wie in tensor_basic.
    pub fn add<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, b: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.bin(self.table.add, c, a, b, out)
    }
    pub fn mul<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, b: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.bin(self.table.mul, c, a, b, out)
    }
    pub fn sub<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, b: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, sub))?;
        self.bin(self.table.sub, c, a, b, out)
    }
    pub fn div<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, b: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, div))?;
        self.bin(self.table.div, c, a, b, out)
    }
    pub fn scale<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, factor: f32, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        check(unsafe { (self.table.scale)(self.raw, c.raw, a.raw, factor, out.raw) })
    }
    pub fn relu<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.un(self.table.relu, c, a, out)
    }
    /// Über die letzte Achse.
    pub fn softmax<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.un(self.table.softmax, c, a, out)
    }
    /// Summe über die letzte Achse.
    pub fn sum_last<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.un(self.table.sum_last, c, a, out)
    }
    pub fn sigmoid<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, sigmoid))?;
        self.un(self.table.sigmoid, c, a, out)
    }
    pub fn tanh<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, tanh_op))?;
        self.un(self.table.tanh_op, c, a, out)
    }
    pub fn gelu<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, gelu))?;
        self.un(self.table.gelu, c, a, out)
    }
    /// Über die letzte Achse, ohne Gewichte.
    pub fn layer_norm<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, eps: f32, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, layer_norm))?;
        check(unsafe { (self.table.layer_norm)(self.raw, c.raw, a.raw, eps, out.raw) })
    }
    pub fn max_last<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, max_last))?;
        self.un(self.table.max_last, c, a, out)
    }
    /// Tauscht die letzten beiden Achsen.
    pub fn transpose<'r>(&self, c: &mut Commands<'r>, a: &'r GpuTensor<'_>, out: &'r GpuTensor<'_>) -> Result<(), Error> {
        self.has(std::mem::offset_of!(sys::nhal_compute_tensor_gpu_v1, transpose))?;
        self.un(self.table.transpose, c, a, out)
    }
}

impl Drop for GpuTensors<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.table.destroy)(self.raw) };
    }
}

impl GpuTensor<'_> {
    pub fn shape(&self) -> &[u32] {
        &self.shape
    }
    pub fn len(&self) -> usize {
        unsafe { (self.table.element_count)(self.raw) as usize }
    }
    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }
    /// Genau `len()` Werte; wirkt vor allen danach abgeschickten Befehlslisten.
    pub fn upload(&self, data: &[f32]) -> Result<(), Error> {
        if data.len() != self.len() {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(TensorGpu::NAME.to_string()),
                reason: "upload braucht genau so viele Werte wie der Tensor".to_string(),
            });
        }
        check(unsafe { (self.table.upload)(self.raw, data.as_ptr()) })
    }
    /// Liest nach der bisher abgeschickten Arbeit; blockiert bis dahin.
    pub fn download(&self) -> Result<Vec<f32>, Error> {
        let mut out = vec![0f32; self.len()];
        let mut st = ReadState { done: false, code: 0 };
        check(unsafe {
            (self.table.download)(self.raw, out.as_mut_ptr(), Some(read_done), (&mut st as *mut ReadState).cast())
        })?;
        while !st.done {
            unsafe { (self.shared.t().poll)() };
            if !st.done {
                std::thread::sleep(std::time::Duration::from_micros(200));
            }
        }
        if st.code != 0 {
            return Err(Error {
                code: Code::from_raw(st.code),
                feature: Some(TensorGpu::NAME.to_string()),
                reason: "download fehlgeschlagen".to_string(),
            });
        }
        Ok(out)
    }
}

impl Drop for GpuTensor<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.table.tensor_destroy)(self.raw) };
    }
}

impl<'a> Gpu<'a> {
    /// compute.tensor_gpu für dieses Gerät (muss bereit sein); None, wenn das Feature nicht aktiv ist.
    pub fn tensors(&self, ctx: &'a Context) -> Option<Result<GpuTensors<'a>, Error>> {
        let table = ctx.table::<TensorGpu>()?;
        let mut raw = std::ptr::null_mut();
        Some(check(unsafe { (table.create)(self.shared.table, &mut raw) }).map(|_| GpuTensors {
            shared: self.shared.clone(),
            table,
            raw,
        }))
    }
}

/* ── gfx.device: Texturen und Render-Pass (ohne eigene Shader) ──────────── */

/// Texturformat (wie nhal_gfx_format).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Format {
    R8Unorm = 1,
    Rgba8Unorm,
    Rgba8Srgb,
    Bgra8Unorm,
    Bgra8Srgb,
    R32Float,
    Rg32Float,
    Rgba16Float,
    Rgba32Float,
    Depth32Float,
    Depth16Unorm,
    Depth24Stencil8,
    R16Float,
    Rg16Float,
    /// nur, wo `Gpu::format_support` es meldet (WebGPU: Adapter-Feature)
    Rgba16Unorm,
}

/// Textur-Verwendung (Bits wie NHAL_GFX_TEXTURE_*).
pub mod texture_usage {
    pub const SAMPLED: u32 = 1 << 0;
    pub const STORAGE: u32 = 1 << 1;
    pub const RENDER_TARGET: u32 = 1 << 2;
    pub const COPY_SRC: u32 = 1 << 3;
    pub const COPY_DST: u32 = 1 << 4;
}

/// 2D-Textur; `Drop` wartet die abgeschickte Arbeit ab.
pub struct Texture<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_texture,
    /// false = Textur einer Oberfläche (gehört der Oberfläche)
    owned: bool,
    width: u32,
    height: u32,
    _ctx: PhantomData<&'a Context>,
}

impl Texture<'_> {
    pub fn width(&self) -> u32 {
        self.width
    }
    pub fn height(&self) -> u32 {
        self.height
    }
    /// Ganze Textur schreiben (Usage COPY_DST); `data` hat `bytes_per_row × height` Bytes.
    pub fn write(&self, data: &[u8], bytes_per_row: u32) -> Result<(), Error> {
        if (data.len() as u64) < bytes_per_row as u64 * self.height as u64 {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(GfxDevice::NAME.to_string()),
                reason: "zu wenig Daten für die Textur".to_string(),
            });
        }
        check(unsafe { (self.shared.t().texture_write)(self.raw, data.as_ptr().cast(), bytes_per_row) })
    }
    /// Bequem: RGBA8-Pixel als 0xAABBGGRR (Byte 0 = Rot).
    pub fn write_rgba(&self, pixels: &[u32]) -> Result<(), Error> {
        let bytes: Vec<u8> = pixels.iter().flat_map(|p| p.to_le_bytes()).collect();
        self.write(&bytes, self.width * 4)
    }
}

impl Drop for Texture<'_> {
    fn drop(&mut self) {
        if self.owned {
            self.shared.settle();
            unsafe { (self.shared.t().texture_destroy)(self.raw) };
        }
    }
}

impl<'a> Gpu<'a> {
    /// 2D-Textur ohne MSAA und Mip-Stufen.
    pub fn texture(&self, width: u32, height: u32, format: Format, usage: u32) -> Result<Texture<'a>, Error> {
        self.texture_ex(width, height, format, usage, 1)
    }
    /// 2D-Textur; `sample_count` 1 oder 4 (MSAA, nur RENDER_TARGET).
    pub fn texture_ex(&self, width: u32, height: u32, format: Format, usage: u32, sample_count: u32) -> Result<Texture<'a>, Error> {
        let d = sys::nhal_gfx_texture_desc {
            width,
            height,
            format: format as c_int,
            usage,
            sample_count,
            mip_levels: 1,
            array_layers: 1,
            dimension: 0,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().texture_create)(&d, &mut raw) })?;
        Ok(Texture { shared: self.shared.clone(), raw, owned: true, width, height, _ctx: PhantomData })
    }
}

impl<'r> Commands<'r> {
    /// Render-Pass mit einem Farbziel; `clear` = Some(Farbe) löscht, None behält den Inhalt.
    /// `resolve`: bei MSAA das Ziel des Auflösens.
    pub fn render_pass(
        &mut self,
        target: &'r Texture<'_>,
        resolve: Option<&'r Texture<'_>>,
        clear: Option<[f32; 4]>,
    ) -> Result<RenderPass<'_, 'r>, Error> {
        self.render_pass_raw(target, resolve, clear, None)
    }

    fn render_pass_raw(
        &mut self,
        target: &'r Texture<'_>,
        resolve: Option<&'r Texture<'_>>,
        clear: Option<[f32; 4]>,
        depth: Option<(&'r Texture<'_>, Option<f32>)>,
    ) -> Result<RenderPass<'_, 'r>, Error> {
        let none = sys::nhal_gfx_color_attachment {
            texture: std::ptr::null_mut(),
            resolve: std::ptr::null_mut(),
            load: 0,
            store: 0,
            clear_color: [0.0; 4],
        };
        let mut d: sys::nhal_gfx_render_pass_desc = unsafe { std::mem::zeroed() };
        d.color_count = 1;
        d.colors = [none; sys::NHAL_GFX_MAX_COLOR_TARGETS];
        d.colors[0] = sys::nhal_gfx_color_attachment {
            texture: target.raw,
            resolve: resolve.map_or(std::ptr::null_mut(), |t| t.raw),
            load: if clear.is_some() { 0 } else { 1 },
            store: if resolve.is_some() { 1 } else { 0 },
            clear_color: clear.unwrap_or([0.0; 4]),
        };
        d.clear_depth = 1.0;
        if let Some((t, c)) = depth {
            d.depth = t.raw;
            d.depth_load = if c.is_some() { 0 } else { 1 };
            d.clear_depth = c.unwrap_or(1.0);
        }
        let p = unsafe { (self.shared.t().render_pass_begin)(self.raw, &d) };
        if p.is_null() {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(GfxDevice::NAME.to_string()),
                reason: "render_pass_begin fehlgeschlagen (Grund kommt beim submit)".to_string(),
            });
        }
        Ok(RenderPass { shared: &self.shared, raw: p, _res: PhantomData })
    }
    /// Kopiert die ganze Textur (Usage COPY_SRC) in einen Puffer; `bytes_per_row` Vielfaches von 256.
    pub fn copy_texture_to_buffer(&mut self, src: &'r Texture<'_>, dst: &'r Buffer<'_>, dst_offset: u64, bytes_per_row: u32) {
        unsafe { (self.shared.t().commands_copy_texture_to_buffer)(self.raw, src.raw, dst.raw, dst_offset, bytes_per_row) }
    }
}

/// Offener Render-Pass; `Drop` beendet ihn. Zeichnen darin z. B. über `Batch2d::end`.
pub struct RenderPass<'c, 'r> {
    shared: &'c GpuShared,
    raw: *mut sys::nhal_gfx_pass,
    _res: PhantomData<&'r ()>,
}

impl<'r> RenderPass<'_, 'r> {
    pub fn set_pipeline(&mut self, pipeline: &'r Pipeline<'_>) {
        unsafe { (self.shared.t().pass_set_pipeline)(self.raw, pipeline.raw) }
    }
    pub fn set_vertex_buffer(&mut self, index: u32, buffer: &'r Buffer<'_>, offset: u64) {
        unsafe { (self.shared.t().pass_set_vertex_buffer)(self.raw, index, buffer.raw, offset) }
    }
    /// `uint32` = 32-Bit-Indizes, sonst 16 Bit.
    pub fn set_index_buffer(&mut self, buffer: &'r Buffer<'_>, uint32: bool, offset: u64) {
        unsafe { (self.shared.t().pass_set_index_buffer)(self.raw, buffer.raw, uint32 as c_int, offset) }
    }
    /// size 0 = bis zum Ende; Uniform-Offsets Vielfaches von 256.
    pub fn set_buffer(&mut self, slot: u32, buffer: &'r Buffer<'_>, offset: u64, size: u64) {
        unsafe { (self.shared.t().pass_set_buffer)(self.raw, slot, buffer.raw, offset, size) }
    }
    pub fn set_texture(&mut self, slot: u32, texture: &'r Texture<'_>) {
        unsafe { (self.shared.t().pass_set_texture)(self.raw, slot, texture.raw) }
    }
    pub fn set_sampler(&mut self, slot: u32, sampler: &'r Sampler<'_>) {
        unsafe { (self.shared.t().pass_set_sampler)(self.raw, slot, sampler.raw) }
    }
    /// Push-Konstanten (Vielfaches von 4 Bytes, höchstens 128); gelten für die folgenden Draws.
    pub fn set_constants(&mut self, data: &[u8]) {
        unsafe { (self.shared.t().pass_set_constants)(self.raw, data.as_ptr().cast(), data.len() as u32) }
    }
    /// Gruppe 0–2; bleibt über Pipeline-Wechsel gesetzt.
    pub fn set_group(&mut self, index: u32, group: &'r Group<'_, '_>) {
        unsafe { (self.shared.t().pass_set_group)(self.raw, index, group.raw) }
    }
    pub fn set_stencil_reference(&mut self, reference: u32) {
        unsafe { (self.shared.t().pass_set_stencil_reference)(self.raw, reference) }
    }
    /// Argumente {vertex_count, instance_count, first_vertex, first_instance} als u32 ab offset (Usage INDIRECT).
    pub fn draw_indirect(&mut self, args: &'r Buffer<'_>, offset: u64) {
        unsafe { (self.shared.t().pass_draw_indirect)(self.raw, args.raw, offset) }
    }
    /// Argumente {index_count, instance_count, first_index, base_vertex, first_instance} ab offset.
    pub fn draw_indexed_indirect(&mut self, args: &'r Buffer<'_>, offset: u64) {
        unsafe { (self.shared.t().pass_draw_indexed_indirect)(self.raw, args.raw, offset) }
    }
    /// Nur im Pass mit Occlusion-Set; nicht verschachtelt.
    pub fn begin_occlusion(&mut self, index: u32) {
        unsafe { (self.shared.t().pass_begin_occlusion)(self.raw, index) }
    }
    pub fn end_occlusion(&mut self) {
        unsafe { (self.shared.t().pass_end_occlusion)(self.raw) }
    }
    pub fn draw(&mut self, vertex_count: u32, instance_count: u32, first_vertex: u32, first_instance: u32) {
        unsafe { (self.shared.t().pass_draw)(self.raw, vertex_count, instance_count, first_vertex, first_instance) }
    }
    pub fn draw_indexed(&mut self, index_count: u32, instance_count: u32, first_index: u32, base_vertex: i32, first_instance: u32) {
        unsafe { (self.shared.t().pass_draw_indexed)(self.raw, index_count, instance_count, first_index, base_vertex, first_instance) }
    }
    pub fn set_viewport(&mut self, x: f32, y: f32, width: f32, height: f32) {
        unsafe { (self.shared.t().pass_set_viewport)(self.raw, x, y, width, height) }
    }
    /// Pixel; muss im Ziel liegen.
    pub fn set_scissor(&mut self, x: u32, y: u32, width: u32, height: u32) {
        unsafe { (self.shared.t().pass_set_scissor)(self.raw, x, y, width, height) }
    }
}

impl Drop for RenderPass<'_, '_> {
    fn drop(&mut self) {
        unsafe { (self.shared.t().pass_end)(self.raw) };
    }
}

/* ── gfx2d.batch ─────────────────────────────────────────────────────────── */

pub struct Gfx2dBatch;
impl Feature for Gfx2dBatch {
    const NAME: &'static str = "gfx2d.batch";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx2d_batch_v1;
}

pub type Rect2d = sys::nhal_gfx2d_rect;
pub type Vertex2d = sys::nhal_gfx2d_vertex;
pub type Glyph = sys::nhal_gfx2d_glyph;

/// Sprite: Zielrechteck in Pixeln, Ausschnitt `uv` (None = ganze Textur), Drehung im Uhrzeigersinn
/// um `origin` (0..1 relativ zum Rechteck), Farbe 0xAABBGGRR (0 = weiß).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Sprite {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub uv: Option<Rect2d>,
    pub rotation: f32,
    pub origin: (f32, f32),
    pub color: u32,
}

/// Kachelkarte; `tiles` zeilenweise, 0xFFFF = leer.
pub struct Tilemap<'t, 'd> {
    pub atlas: &'t Texture<'t>,
    pub atlas_columns: u32,
    pub atlas_rows: u32,
    pub tiles: &'d [u16],
    pub map_width: u32,
    pub map_height: u32,
    pub x: f32,
    pub y: f32,
    pub tile_width: f32,
    pub tile_height: f32,
    pub color: u32,
}

/// Eigene Schrift eines Batches (aus `Batch2d::font_create`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FontId(usize);

/// Einstellungen für `Gpu::batch2d`.
#[derive(Clone, Copy, Debug)]
pub struct Batch2dDesc {
    pub color_format: Format,
    /// 1 oder 4
    pub sample_count: u32,
    /// true = linear, false = nächster Texel (Pixel-Grafik)
    pub linear: bool,
    /// 0 = 65536
    pub max_vertices: u32,
    /// 0 = 98304
    pub max_indices: u32,
}

impl Default for Batch2dDesc {
    fn default() -> Self {
        Batch2dDesc { color_format: Format::Rgba8Unorm, sample_count: 1, linear: false, max_vertices: 0, max_indices: 0 }
    }
}

/// 2D-Zeichnen (Sprites, Rechtecke, Tilemaps, Text, Dreiecke) über gfx.device.
/// Texturen, die der Batch benutzt, müssen ihn überleben (`'t`). Die Befehlsliste mit dem
/// Pass aus `end` muss vor dem nächsten `end` abgeschickt werden (prüft der Compiler).
pub struct Batch2d<'a, 't> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_gfx2d_batch_v1,
    raw: *mut sys::nhal_gfx2d_batch,
    fonts: Vec<*mut sys::nhal_gfx2d_font>,
    _tex: PhantomData<&'t ()>,
}

fn c_text(s: &str) -> CString {
    let cut = s.split('\0').next().unwrap_or("");
    CString::new(cut).unwrap_or_default()
}

impl<'a> Gpu<'a> {
    /// gfx2d.batch für dieses Gerät (muss bereit sein); None, wenn das Feature nicht aktiv ist.
    pub fn batch2d<'t>(&self, ctx: &'a Context, desc: &Batch2dDesc) -> Option<Result<Batch2d<'a, 't>, Error>> {
        let table = ctx.table::<Gfx2dBatch>()?;
        let d = sys::nhal_gfx2d_desc {
            color_format: desc.color_format as c_int,
            sample_count: desc.sample_count,
            filter: desc.linear as c_int,
            max_vertices: desc.max_vertices,
            max_indices: desc.max_indices,
        };
        let mut raw = std::ptr::null_mut();
        Some(check(unsafe { (table.create)(self.shared.table, &d, &mut raw) }).map(|_| Batch2d {
            shared: self.shared.clone(),
            table,
            raw,
            fonts: Vec::new(),
            _tex: PhantomData,
        }))
    }
}

impl<'t> Batch2d<'_, 't> {
    fn font(&self, font: Option<FontId>) -> *const sys::nhal_gfx2d_font {
        match font.and_then(|f| self.fonts.get(f.0)).filter(|p| !p.is_null()) {
            Some(p) => *p,
            None => unsafe { (self.table.font_builtin)(self.raw) },
        }
    }
    /// Beginnt ein Bild der Größe width × height Pixel.
    pub fn begin(&mut self, width: u32, height: u32) {
        unsafe { (self.table.begin)(self.raw, width, height) }
    }
    /// Lädt hoch und zeichnet in den Pass; `Code::OutOfMemory` = nicht alles passte, der Rest ist gezeichnet.
    /// Der Batch bleibt geliehen, bis die Befehlsliste abgeschickt ist – so kann kein weiteres
    /// `end` die Daten überschreiben, die die GPU noch lesen soll.
    pub fn end<'r>(&'r mut self, pass: &mut RenderPass<'_, 'r>) -> Result<(), Error> {
        check(unsafe { (self.table.end)(self.raw, pass.raw) })
    }
    /// Clip-Rechteck in Pixeln für alle folgenden Aufrufe; None = ganzes Bild.
    pub fn set_clip(&mut self, clip: Option<Rect2d>) {
        unsafe { (self.table.set_clip)(self.raw, clip.as_ref().map_or(std::ptr::null(), |c| c)) }
    }
    pub fn rect(&mut self, x: f32, y: f32, w: f32, h: f32, color: u32) {
        unsafe { (self.table.rect)(self.raw, x, y, w, h, color) }
    }
    /// texture None = weiß.
    pub fn sprite(&mut self, texture: Option<&'t Texture<'_>>, s: &Sprite) {
        let raw = sys::nhal_gfx2d_sprite {
            x: s.x,
            y: s.y,
            w: s.w,
            h: s.h,
            uv: s.uv.unwrap_or_default(),
            rotation: s.rotation,
            origin_x: s.origin.0,
            origin_y: s.origin.1,
            color: s.color,
        };
        unsafe { (self.table.sprite)(self.raw, texture.map_or(std::ptr::null_mut(), |t| t.raw), &raw) }
    }
    /// Zeichnet nur Kacheln im Bild bzw. Clip; zu wenige Kacheln für die Kartengröße = Fehler.
    pub fn tilemap(&mut self, map: &Tilemap<'t, '_>) -> Result<(), Error> {
        if (map.tiles.len() as u64) < map.map_width as u64 * map.map_height as u64 {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(Gfx2dBatch::NAME.to_string()),
                reason: "tiles hat weniger Einträge als map_width × map_height".to_string(),
            });
        }
        let raw = sys::nhal_gfx2d_tilemap {
            atlas: map.atlas.raw,
            atlas_columns: map.atlas_columns,
            atlas_rows: map.atlas_rows,
            tiles: map.tiles.as_ptr(),
            map_width: map.map_width,
            map_height: map.map_height,
            x: map.x,
            y: map.y,
            tile_width: map.tile_width,
            tile_height: map.tile_height,
            color: map.color,
        };
        unsafe { (self.table.tilemap)(self.raw, &raw) };
        Ok(())
    }
    /// Freie Dreiecke (z. B. aus einer Immediate-Mode-UI); Indizes außerhalb der Vertices = Fehler.
    pub fn triangles(&mut self, texture: Option<&'t Texture<'_>>, vertices: &[Vertex2d], indices: &[u32]) -> Result<(), Error> {
        if indices.iter().any(|&i| i as usize >= vertices.len()) {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(Gfx2dBatch::NAME.to_string()),
                reason: "Index außerhalb der Vertices".to_string(),
            });
        }
        let tex = texture.map_or(std::ptr::null_mut(), |t| t.raw);
        unsafe {
            (self.table.triangles)(self.raw, tex, vertices.as_ptr(), vertices.len() as u32, indices.as_ptr(), indices.len() as u32)
        };
        Ok(())
    }
    /// UTF-8-Text ab der linken oberen Ecke; font None = eingebaute 5×8-Schrift. Liefert die Breite.
    pub fn text(&mut self, font: Option<FontId>, x: f32, y: f32, scale: f32, color: u32, text: &str) -> f32 {
        let s = c_text(text);
        unsafe { (self.table.text)(self.raw, self.font(font), x, y, scale, color, s.as_ptr()) }
    }
    /// Breite und Höhe wie `text`, ohne zu zeichnen.
    pub fn measure(&mut self, font: Option<FontId>, scale: f32, text: &str) -> (f32, f32) {
        let s = c_text(text);
        let mut h = 0f32;
        let w = unsafe { (self.table.measure)(self.raw, self.font(font), scale, s.as_ptr(), &mut h) };
        (w, h)
    }
    /// Eigene Bitmap-Schrift; der Atlas (Usage SAMPLED) muss den Batch überleben.
    pub fn font_create(&mut self, atlas: &'t Texture<'_>, glyphs: &[Glyph], line_height: u32) -> Result<FontId, Error> {
        let d = sys::nhal_gfx2d_font_desc {
            atlas: atlas.raw,
            atlas_width: atlas.width,
            atlas_height: atlas.height,
            glyphs: glyphs.as_ptr(),
            glyph_count: glyphs.len() as u32,
            line_height,
        };
        let mut f = std::ptr::null_mut();
        check(unsafe { (self.table.font_create)(self.raw, &d, &mut f) })?;
        self.fonts.push(f);
        Ok(FontId(self.fonts.len() - 1))
    }
    /// Gibt eine eigene Schrift frei; danach zeichnet die Id mit der eingebauten Schrift.
    pub fn font_destroy(&mut self, font: FontId) {
        if let Some(p) = self.fonts.get_mut(font.0) {
            if !p.is_null() {
                self.shared.settle();
                unsafe { (self.table.font_destroy)(self.raw, *p) };
                *p = std::ptr::null_mut();
            }
        }
    }
}

impl Drop for Batch2d<'_, '_> {
    fn drop(&mut self) {
        self.shared.settle();
        for f in self.fonts.drain(..).filter(|p| !p.is_null()) {
            unsafe { (self.table.font_destroy)(self.raw, f) };
        }
        unsafe { (self.table.destroy)(self.raw) };
    }
}

/* ── ui.basic ────────────────────────────────────────────────────────────── */

pub struct UiBasic;
impl Feature for UiBasic {
    const NAME: &'static str = "ui.basic";
    const VERSION: u32 = 1;
    type Table = sys::nhal_ui_basic_v1;
}

/// Aussehen der UI (Farben 0xAABBGGRR); `Ui::default_style` liefert die Vorgabe.
pub type UiStyle = sys::nhal_ui_style;

/// Maustasten und Tasten für `UiInput`.
pub mod ui_input {
    pub const MOUSE_LEFT: u32 = 1 << 0;
    pub const MOUSE_RIGHT: u32 = 1 << 1;
    pub const KEY_BACKSPACE: u32 = 1 << 0;
    pub const KEY_DELETE: u32 = 1 << 1;
    pub const KEY_LEFT: u32 = 1 << 2;
    pub const KEY_RIGHT: u32 = 1 << 3;
    pub const KEY_HOME: u32 = 1 << 4;
    pub const KEY_END: u32 = 1 << 5;
    pub const KEY_ENTER: u32 = 1 << 6;
    pub const KEY_ESCAPE: u32 = 1 << 7;
    /// Fensterflags
    pub const WINDOW_NO_MOVE: u32 = 1 << 0;
    pub const WINDOW_NO_TITLE: u32 = 1 << 1;
    /// tree_node: beim ersten Erscheinen offen
    pub const TREE_DEFAULT_OPEN: u32 = 1 << 0;
}

/// Eingaben eines Frames; Maus außerhalb des Bildes = keine Maus.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct UiInput {
    pub width: f32,
    pub height: f32,
    pub mouse_x: f32,
    pub mouse_y: f32,
    /// `ui_input::MOUSE_*`, gerade gedrückt
    pub mouse_buttons: u32,
    /// `ui_input::KEY_*`, in diesem Frame gedrückt
    pub keys: u32,
    /// in diesem Frame getippter Text
    pub text: Option<String>,
    /// Zeilen, positiv = nach oben
    pub wheel: f32,
}

/// Immediate-Mode-UI, die in ihren eigenen `Batch2d` zeichnet. Pro Frame:
/// `batch().begin`, `begin_frame`, Widgets, `end_frame`, dann `batch().end(pass)`.
pub struct Ui<'a, 't> {
    table: &'a sys::nhal_ui_basic_v1,
    raw: sys::Ui,
    text: Option<CString>,
    batch: Batch2d<'a, 't>,
}

impl<'a, 't> Ui<'a, 't> {
    /// Übernimmt den Batch; `Code::Unsupported`, wenn ui.basic nicht aktiv ist.
    pub fn new(ctx: &'a Context, batch: Batch2d<'a, 't>, style: Option<&UiStyle>) -> Result<Self, Error> {
        let table = ctx.table::<UiBasic>().ok_or_else(|| missing(UiBasic::NAME, "ui.basic"))?;
        let d = sys::nhal_ui_desc {
            gfx2d: batch.table,
            batch: batch.raw,
            style: style.map_or(std::ptr::null(), |s| s),
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (table.create)(&d, &mut raw) })?;
        Ok(Ui { table, raw, text: None, batch })
    }
    pub fn default_style(&self) -> UiStyle {
        let mut s = UiStyle::default();
        unsafe { (self.table.default_style)(&mut s) };
        s
    }
    pub fn set_style(&mut self, style: &UiStyle) {
        unsafe { (self.table.set_style)(self.raw, style) }
    }
    /// Der Batch, in den die UI zeichnet (für begin/end und eigenes Zeichnen).
    pub fn batch(&mut self) -> &mut Batch2d<'a, 't> {
        &mut self.batch
    }
    /// Nach `batch().begin(...)`.
    pub fn begin_frame(&mut self, input: &UiInput) {
        self.text = input.text.as_deref().map(c_text);
        let i = sys::nhal_ui_input {
            width: input.width,
            height: input.height,
            mouse_x: input.mouse_x,
            mouse_y: input.mouse_y,
            mouse_buttons: input.mouse_buttons,
            keys: input.keys,
            text: self.text.as_ref().map_or(std::ptr::null(), |t| t.as_ptr()),
            wheel: input.wheel,
        };
        unsafe { (self.table.begin_frame)(self.raw, &i) }
    }
    pub fn end_frame(&mut self) {
        unsafe { (self.table.end_frame)(self.raw) };
        self.text = None;
    }
    /// Maus gehört der UI (ab dem nächsten Frame) – nicht an das Spiel weitergeben.
    pub fn want_mouse(&self) -> bool {
        unsafe { (self.table.want_mouse)(self.raw) }
    }
    /// Ein Textfeld hat den Fokus – Tasten nicht an das Spiel weitergeben.
    pub fn want_keyboard(&self) -> bool {
        unsafe { (self.table.want_keyboard)(self.raw) }
    }
    /// Fenster; beim Ziehen ändert die UI `rect.x/y`. Flags `ui_input::WINDOW_*`.
    pub fn window_begin(&mut self, title: &str, rect: &mut Rect2d, flags: u32) {
        let t = c_text(title);
        unsafe { (self.table.window_begin)(self.raw, t.as_ptr(), rect, flags) }
    }
    pub fn window_end(&mut self) {
        unsafe { (self.table.window_end)(self.raw) }
    }
    pub fn label(&mut self, text: &str) {
        let t = c_text(text);
        unsafe { (self.table.label)(self.raw, t.as_ptr()) }
    }
    /// true = geklickt (beim Loslassen über dem Button).
    pub fn button(&mut self, label: &str) -> bool {
        let t = c_text(label);
        unsafe { (self.table.button)(self.raw, t.as_ptr()) }
    }
    pub fn checkbox(&mut self, label: &str, value: &mut bool) -> bool {
        let t = c_text(label);
        unsafe { (self.table.checkbox)(self.raw, t.as_ptr(), value) }
    }
    /// `value` bekommt `option`, wenn angeklickt.
    pub fn radio(&mut self, label: &str, value: &mut i32, option: i32) -> bool {
        let t = c_text(label);
        unsafe { (self.table.radio)(self.raw, t.as_ptr(), value, option) }
    }
    pub fn slider(&mut self, label: &str, value: &mut f32, min: f32, max: f32) -> bool {
        let t = c_text(label);
        unsafe { (self.table.slider)(self.raw, t.as_ptr(), value, min, max) }
    }
    /// Textfeld mit höchstens `capacity - 1` Bytes UTF-8; Enter oder Escape beendet die Eingabe.
    pub fn text_input(&mut self, label: &str, value: &mut String, capacity: usize) -> bool {
        let cap = capacity.max(1);
        let mut buf = vec![0u8; cap];
        let mut n = value.len().min(cap - 1);
        while !value.is_char_boundary(n) {
            n -= 1;
        }
        let src = &value.as_bytes()[..n];
        let n = src.iter().position(|&b| b == 0).unwrap_or(n);
        buf[..n].copy_from_slice(&src[..n]);
        let t = c_text(label);
        let changed = unsafe { (self.table.text_input)(self.raw, t.as_ptr(), buf.as_mut_ptr().cast(), cap) };
        let end = buf.iter().position(|&b| b == 0).unwrap_or(cap);
        let s = String::from_utf8_lossy(&buf[..end]).into_owned();
        if *value != s {
            *value = s;
        }
        changed
    }
    /// fraction 0..1, optional mit Text darüber.
    pub fn progress(&mut self, fraction: f32, overlay: Option<&str>) {
        let o = overlay.map(c_text);
        unsafe { (self.table.progress)(self.raw, fraction, o.as_ref().map_or(std::ptr::null(), |o| o.as_ptr())) }
    }
    pub fn separator(&mut self) {
        unsafe { (self.table.separator)(self.raw) }
    }
    pub fn same_line(&mut self) {
        unsafe { (self.table.same_line)(self.raw) }
    }
    /// Rechteck des zuletzt gesetzten Widgets.
    pub fn last_item(&self) -> Rect2d {
        unsafe { (self.table.last_item)(self.raw) }
    }
    /// Liste mit `rows` sichtbaren Zeilen; `selected` Index oder −1. true = Auswahl geändert.
    pub fn listbox(&mut self, label: &str, items: &[&str], selected: &mut i32, rows: i32) -> bool {
        let owned: Vec<CString> = items.iter().map(|s| c_text(s)).collect();
        let ptrs: Vec<*const c_char> = owned.iter().map(|s| s.as_ptr()).collect();
        let t = c_text(label);
        unsafe { (self.table.listbox)(self.raw, t.as_ptr(), ptrs.as_ptr(), ptrs.len() as c_int, selected, rows) }
    }
    /// Aufklappbarer Knoten; true = offen, dann Kinder und `tree_pop`.
    pub fn tree_node(&mut self, label: &str, flags: u32) -> bool {
        let t = c_text(label);
        unsafe { (self.table.tree_node)(self.raw, t.as_ptr(), flags) }
    }
    pub fn tree_pop(&mut self) {
        unsafe { (self.table.tree_pop)(self.raw) }
    }
    /// Zeile über die ganze Breite; true = angeklickt.
    pub fn selectable(&mut self, label: &str, selected: bool) -> bool {
        let t = c_text(label);
        unsafe { (self.table.selectable)(self.raw, t.as_ptr(), selected) }
    }
    /// Tabelle mit 1–16 Spalten; `widths` in Pixeln (0 = Rest gleich verteilt), None = alle gleich.
    pub fn table_begin(&mut self, label: &str, columns: usize, widths: Option<&[f32]>) -> Result<(), Error> {
        if !(1..=16).contains(&columns) || widths.is_some_and(|w| w.len() < columns) {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(UiBasic::NAME.to_string()),
                reason: "1–16 Spalten, widths mit einem Wert je Spalte".to_string(),
            });
        }
        let t = c_text(label);
        unsafe { (self.table.table_begin)(self.raw, t.as_ptr(), columns as c_int, widths.map_or(std::ptr::null(), |w| w.as_ptr())) };
        Ok(())
    }
    /// Kopfzeile; ein Name je Spalte.
    pub fn table_header(&mut self, names: &[&str]) {
        let owned: Vec<CString> = names.iter().map(|s| c_text(s)).collect();
        let mut ptrs: Vec<*const c_char> = owned.iter().map(|s| s.as_ptr()).collect();
        ptrs.resize(16, c"".as_ptr());
        unsafe { (self.table.table_header)(self.raw, ptrs.as_ptr()) }
    }
    pub fn table_next_column(&mut self) {
        unsafe { (self.table.table_next_column)(self.raw) }
    }
    pub fn table_end(&mut self) {
        unsafe { (self.table.table_end)(self.raw) }
    }
    /// Schrift des Batches für allen Text; None = eingebaute 5×8-Schrift.
    pub fn set_font(&mut self, font: Option<FontId>, scale: f32) {
        let f = match font {
            Some(_) => self.batch.font(font),
            None => std::ptr::null(),
        };
        unsafe { (self.table.set_font)(self.raw, f, scale) }
    }
    /// Textcursor des fokussierten Textfelds aus diesem Frame (Pixel); None = kein Fokus.
    /// Durch den scale des Fensters geteilt an `Window::set_text_input_rect` geben.
    pub fn text_cursor(&self) -> Option<Rect2d> {
        let end = std::mem::offset_of!(sys::nhal_ui_basic_v1, text_cursor) + std::mem::size_of::<usize>();
        if (self.table.struct_size as usize) < end {
            return None;
        }
        let mut r = Rect2d { x: 0.0, y: 0.0, w: 0.0, h: 0.0 };
        unsafe { (self.table.text_cursor)(self.raw, &mut r) }.then_some(r)
    }
}

impl Drop for Ui<'_, '_> {
    fn drop(&mut self) {
        unsafe { (self.table.destroy)(self.raw) };
    }
}

/* ── gfx.device: Oberflächen ─────────────────────────────────────────────── */

/// Farbraum der Ausgabe (nhal_gfx_color_space).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
#[repr(i32)]
pub enum ColorSpace {
    /// Standard: 8 Bit je Kanal, Werte 0..1.
    #[default]
    Srgb = 0,
    /// HDR (EDR bzw. scRGB): RGBA16_FLOAT, linear, 1.0 = SDR-Weiß, größere Werte heller.
    ExtendedLinear = 1,
}

/// Einstellungen für `Surface::configure_ex`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SurfaceConfig {
    pub width: u32,
    pub height: u32,
    /// an den Bildschirm takten (Web: immer)
    pub vsync: bool,
    /// Farbtextur als *_SRGB (nicht zusammen mit `ColorSpace::ExtendedLinear`)
    pub srgb: bool,
    /// Farbraum; was geht, sagt `Surface::color_spaces`
    pub color_space: ColorSpace,
}

fn raw_surface_config(c: &SurfaceConfig, depth: c_int) -> sys::nhal_gfx_surface_config {
    sys::nhal_gfx_surface_config {
        struct_size: std::mem::size_of::<sys::nhal_gfx_surface_config>() as u32,
        width: c.width,
        height: c.height,
        vsync: c.vsync,
        srgb: c.srgb,
        depth_format: depth,
        color_space: c.color_space as c_int,
    }
}

/// Oberfläche eines NHAL-Fensters; das native Objekt dahinter regelt NHAL.
pub struct Surface<'a, 'w> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_surface,
    size: (u32, u32),
    _ctx: PhantomData<(&'a Context, &'w ())>,
}

/// Textur der Oberfläche für ein Bild; `present` zeigt sie (nach dem submit der Befehlsliste).
pub struct Frame<'s, 'a, 'w> {
    surface: &'s mut Surface<'a, 'w>,
    texture: Texture<'a>,
}

impl<'a> Gpu<'a> {
    /// Oberfläche für ein Fenster aus window.basic; danach `configure`.
    pub fn surface<'w>(&self, window: &'w Window<'_>) -> Result<Surface<'a, 'w>, Error> {
        let r = sys::nhal_gfx_window_ref { windows: window.table, window: window.id };
        let d = sys::nhal_gfx_surface_desc {
            kind: sys::NHAL_GFX_SURFACE_WINDOW,
            handle: (&r as *const sys::nhal_gfx_window_ref).cast_mut().cast(),
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().surface_create)(&d, &mut raw) })?;
        Ok(Surface { shared: self.shared.clone(), raw, size: (0, 0), _ctx: PhantomData })
    }
}

impl<'a, 'w> Surface<'a, 'w> {
    /// Größe in Pixeln; vsync = an den Bildschirm takten.
    pub fn configure(&mut self, width: u32, height: u32, vsync: bool) -> Result<(), Error> {
        self.shared.settle();
        check(unsafe { (self.shared.t().surface_configure)(self.raw, width, height, vsync) })?;
        self.size = (width, height);
        Ok(())
    }
    pub fn configure_ex(&mut self, c: &SurfaceConfig) -> Result<(), Error> {
        self.shared.settle();
        let raw = raw_surface_config(c, 0);
        check(unsafe { (self.shared.t().surface_configure_ex)(self.raw, &raw) })?;
        self.size = (c.width, c.height);
        Ok(())
    }
    /// Ob die Oberfläche diesen Farbraum kann.
    pub fn supports(&self, space: ColorSpace) -> bool {
        unsafe { (self.shared.t().surface_color_spaces)(self.raw) & (1u32 << space as u32) != 0 }
    }
    /// Größter Wert, den der Bildschirm gerade heller zeigt (1.0 = nur SDR); 0 = unbekannt.
    pub fn headroom(&self) -> f32 {
        unsafe { (self.shared.t().surface_headroom)(self.raw) }
    }
    /// Größter Wert, den der Bildschirm überhaupt heller zeigen kann (1.0 = kein HDR); 0 = unbekannt
    /// oder von dieser NHAL-Version nicht geliefert.
    pub fn potential_headroom(&self) -> f32 {
        let t = self.shared.t();
        let end = std::mem::offset_of!(sys::nhal_gfx_device_v2, surface_potential_headroom) + std::mem::size_of::<usize>();
        if (t.struct_size as usize) < end {
            return 0.0;
        }
        unsafe { (t.surface_potential_headroom)(self.raw) }
    }
    /// Format der Farbtextur (für Batch2dDesc und Render-Pipelines).
    pub fn format(&self) -> Option<Format> {
        format_from_raw(unsafe { (self.shared.t().surface_format)(self.raw) })
    }
    /// Textur für das nächste Bild; None = gerade keine frei, später erneut.
    pub fn acquire(&mut self) -> Result<Option<Frame<'_, 'a, 'w>>, Error> {
        let mut t = std::ptr::null_mut();
        let s = unsafe { (self.shared.t().surface_acquire)(self.raw, &mut t) };
        if s.code == sys::NHAL_ERR_BUSY {
            return Ok(None);
        }
        check(s)?;
        let texture = Texture {
            shared: self.shared.clone(),
            raw: t,
            owned: false,
            width: self.size.0,
            height: self.size.1,
            _ctx: PhantomData,
        };
        Ok(Some(Frame { surface: self, texture }))
    }
}

impl<'a> Frame<'_, 'a, '_> {
    pub fn texture(&self) -> &Texture<'a> {
        &self.texture
    }
    /// Zeigt das Bild; die Befehlsliste, die hineinzeichnet, muss abgeschickt sein (prüft der Compiler).
    pub fn present(self) -> Result<(), Error> {
        check(unsafe { (self.surface.shared.t().surface_present)(self.surface.raw) })
    }
}

impl Drop for Surface<'_, '_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().surface_destroy)(self.raw) };
    }
}

fn format_from_raw(v: c_int) -> Option<Format> {
    use Format::*;
    [R8Unorm, Rgba8Unorm, Rgba8Srgb, Bgra8Unorm, Bgra8Srgb, R32Float, Rg32Float, Rgba16Float, Rgba32Float, Depth32Float, Depth16Unorm, Depth24Stencil8, R16Float, Rg16Float, Rgba16Unorm]
        .into_iter()
        .find(|f| *f as c_int == v)
}

/* ── gfx.device: Sampler und Render-Pipelines ────────────────────────────── */

pub struct Sampler<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_sampler,
    _ctx: PhantomData<&'a Context>,
}

impl Drop for Sampler<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().sampler_destroy)(self.raw) };
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VertexFormat {
    Float32 = 1,
    Float32x2,
    Float32x3,
    Float32x4,
    Unorm8x4,
    Uint32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VertexAttribute {
    pub format: VertexFormat,
    pub offset: u32,
    /// WGSL @location(n), MSL [[attribute(n)]]
    pub location: u32,
}

/// Ein Vertex-Puffer: Schrittweite, pro Instanz oder pro Vertex, bis zu 8 Attribute.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VertexLayout<'d> {
    pub stride: u32,
    pub per_instance: bool,
    pub attributes: &'d [VertexAttribute],
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Blend {
    #[default]
    None,
    /// src·a + dst·(1−a)
    Alpha,
    /// src + dst·(1−a)
    Premultiplied,
    /// src·a + dst
    Additive,
    /// src·dst
    Multiply,
    /// src + dst (Farbe und Alpha)
    Add,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Topology {
    #[default]
    Triangles,
    TriangleStrip,
    Lines,
    Points,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Cull {
    #[default]
    None,
    /// Rückseiten weg; vorne = gegen den Uhrzeigersinn
    Back,
    Front,
}

/// Render-Pipeline mit einem Farbziel; Slot-Bindungen gelten für Vertex- und Fragment-Shader.
#[derive(Clone, Copy, Debug)]
pub struct RenderPipelineDesc<'d> {
    pub vertex_entry: &'d str,
    pub fragment_entry: &'d str,
    pub vertex_buffers: &'d [VertexLayout<'d>],
    pub bindings: &'d [(u32, BindingKind)],
    pub constants_size: u32,
    pub color_format: Format,
    pub blend: Blend,
    pub topology: Topology,
    pub cull: Cull,
    /// 1 oder 4 (MSAA)
    pub sample_count: u32,
    /// Some = Tiefentest (LESS) mit diesem Format; der Pass braucht dann eine Tiefentextur.
    pub depth_format: Option<Format>,
    pub depth_write: bool,
    /// Gruppen-Layouts für die Gruppen 0–2 (Slot-Bindungen liegen in Gruppe 0)
    pub groups: [Option<&'d GroupLayout<'d>>; 3],
    /// Mehrere Farbziele (bis 4); leer = eines aus `color_format` und `blend`
    pub colors: &'d [ColorTarget],
    pub depth_compare: Compare,
    /// true = im Uhrzeigersinn ist vorne
    pub front_face_cw: bool,
    /// nur mit Depth24Stencil8
    pub stencil: Option<StencilState>,
    /// (konstant, Steigung, Grenze 0 = keine)
    pub depth_bias: (i32, f32, f32),
}

/// Farbziel einer Pipeline; `write_mask` Bits R=1, G=2, B=4, A=8 (0 = alle).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ColorTarget {
    pub format: Format,
    pub blend: Blend,
    pub write_mask: u32,
}

/// Vergleich für Tiefe, Stencil und Vergleichs-Sampler.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Compare {
    #[default]
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    Equal,
    NotEqual,
    Always,
    Never,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum StencilOp {
    #[default]
    Keep,
    Zero,
    Replace,
    Invert,
    IncrementClamp,
    DecrementClamp,
    IncrementWrap,
    DecrementWrap,
}

/// Stencil einer Seite.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct StencilFace {
    pub compare: Compare,
    pub fail_op: StencilOp,
    pub depth_fail_op: StencilOp,
    pub pass_op: StencilOp,
}

/// Stencil-Test; Masken 0 = 0xFF.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct StencilState {
    pub front: StencilFace,
    pub back: StencilFace,
    pub read_mask: u32,
    pub write_mask: u32,
}

impl StencilFace {
    fn raw(&self) -> sys::nhal_gfx_stencil_face {
        sys::nhal_gfx_stencil_face {
            compare: self.compare as c_int,
            fail_op: self.fail_op as c_int,
            depth_fail_op: self.depth_fail_op as c_int,
            pass_op: self.pass_op as c_int,
        }
    }
}

impl Default for RenderPipelineDesc<'_> {
    fn default() -> Self {
        RenderPipelineDesc {
            vertex_entry: "vs",
            fragment_entry: "fs",
            vertex_buffers: &[],
            bindings: &[],
            constants_size: 0,
            color_format: Format::Rgba8Unorm,
            blend: Blend::None,
            topology: Topology::Triangles,
            cull: Cull::None,
            sample_count: 1,
            depth_format: None,
            depth_write: true,
            groups: [None, None, None],
            colors: &[],
            depth_compare: Compare::Less,
            front_face_cw: false,
            stencil: None,
            depth_bias: (0, 0.0, 0.0),
        }
    }
}

impl<'a> Gpu<'a> {
    /// linear = lineare Filterung, repeat = Kacheln statt Rand halten.
    pub fn sampler(&self, linear: bool, repeat: bool) -> Result<Sampler<'a>, Error> {
        let d = sys::nhal_gfx_sampler_desc {
            filter: linear as c_int,
            address: repeat as c_int,
            mip_filter: 0,
            compare_enable: false,
            compare: 0,
            max_anisotropy: 0,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().sampler_create)(&d, &mut raw) })?;
        Ok(Sampler { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }

    pub fn render_pipeline(&self, shader: &Shader<'_>, d: &RenderPipelineDesc<'_>) -> Result<Pipeline<'a>, Error> {
        let bad = |why: &str| Error { code: Code::InvalidArgument, feature: Some(GfxDevice::NAME.to_string()), reason: why.to_string() };
        if d.vertex_buffers.len() > 4 {
            return Err(bad("höchstens 4 Vertex-Puffer"));
        }
        let mut layouts = Vec::with_capacity(d.vertex_buffers.len());
        for vb in d.vertex_buffers {
            if vb.attributes.len() > 8 {
                return Err(bad("höchstens 8 Attribute je Vertex-Puffer"));
            }
            let mut l = sys::nhal_gfx_vertex_buffer_layout {
                stride: vb.stride,
                per_instance: vb.per_instance,
                attribute_count: vb.attributes.len() as u32,
                ..Default::default()
            };
            for (i, a) in vb.attributes.iter().enumerate() {
                l.attributes[i] = sys::nhal_gfx_vertex_attribute { format: a.format as c_int, offset: a.offset, location: a.location };
            }
            layouts.push(l);
        }
        let b: Vec<sys::nhal_gfx_binding_desc> = d
            .bindings
            .iter()
            .map(|(slot, k)| k.desc(*slot, (1 << 0) | (1 << 1)))
            .collect();
        let (ve, fe) = (c_path(d.vertex_entry)?, c_path(d.fragment_entry)?);
        let layouts_keep: Vec<_> = d.groups.iter().flatten().map(|g| g.inner.clone()).collect();
        if d.colors.len() > sys::NHAL_GFX_MAX_COLOR_TARGETS {
            return Err(bad("höchstens 8 Farbziele"));
        }
        let mut colors = [sys::nhal_gfx_color_target::default(); sys::NHAL_GFX_MAX_COLOR_TARGETS];
        colors[0] = sys::nhal_gfx_color_target { format: d.color_format as c_int, blend: d.blend as c_int, write_mask: 0 };
        for (i, c) in d.colors.iter().enumerate() {
            colors[i] = sys::nhal_gfx_color_target { format: c.format as c_int, blend: c.blend as c_int, write_mask: c.write_mask };
        }
        let st = d.stencil.unwrap_or_default();
        let raw_desc = sys::nhal_gfx_render_pipeline_desc {
            shader: shader.raw,
            vertex_entry: ve.as_ptr(),
            fragment_entry: fe.as_ptr(),
            vertex_buffer_count: layouts.len() as u32,
            vertex_buffers: layouts.as_ptr(),
            binding_count: b.len() as u32,
            bindings: b.as_ptr(),
            groups: d.groups.map(|g| g.map_or(std::ptr::null(), |g| g.inner.raw.cast_const().cast())),
            constants_size: d.constants_size,
            color_count: d.colors.len().max(1) as u32,
            colors,
            depth_format: d.depth_format.map_or(0, |f| f as c_int),
            depth_test: d.depth_format.is_some(),
            depth_write: d.depth_format.is_some() && d.depth_write,
            depth_compare: d.depth_compare as c_int,
            topology: d.topology as c_int,
            cull: d.cull as c_int,
            front_face: d.front_face_cw as c_int,
            sample_count: d.sample_count,
            stencil_test: d.stencil.is_some(),
            stencil_front: st.front.raw(),
            stencil_back: st.back.raw(),
            stencil_read_mask: st.read_mask,
            stencil_write_mask: st.write_mask,
            depth_bias: d.depth_bias.0,
            depth_bias_slope: d.depth_bias.1,
            depth_bias_clamp: d.depth_bias.2,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().render_pipeline_create)(&raw_desc, &mut raw) })?;
        Ok(Pipeline { shared: self.shared.clone(), raw, _layouts: layouts_keep, _ctx: PhantomData })
    }
}

impl<'r> Commands<'r> {
    /// Render-Pass mit Farbziel und Tiefentextur; `clear_depth` Some(Wert) löscht, None behält.
    pub fn render_pass_with_depth(
        &mut self,
        target: &'r Texture<'_>,
        resolve: Option<&'r Texture<'_>>,
        clear: Option<[f32; 4]>,
        depth: &'r Texture<'_>,
        clear_depth: Option<f32>,
    ) -> Result<RenderPass<'_, 'r>, Error> {
        self.render_pass_raw(target, resolve, clear, Some((depth, clear_depth)))
    }
}

/* ── gfx.device: Gruppen, Fences, Mip-Stufen, Views ─────────────────────── */

struct LayoutInner {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_group_layout,
}

impl Drop for LayoutInner {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().group_layout_destroy)(self.raw) };
    }
}

/// Gruppen-Layout; Pipelines und Gruppen halten es selbst am Leben.
#[derive(Clone)]
pub struct GroupLayout<'a> {
    inner: std::rc::Rc<LayoutInner>,
    _ctx: PhantomData<&'a Context>,
}

/// Eintrag einer Gruppe; je Bindung des Layouts genau einer.
pub enum GroupEntry<'res> {
    /// offset Vielfaches von 256; size 0 = bis zum Ende
    Buffer { slot: u32, buffer: &'res Buffer<'res>, offset: u64, size: u64 },
    Texture { slot: u32, texture: &'res Texture<'res> },
    Sampler { slot: u32, sampler: &'res Sampler<'res> },
}

/// Gruppe von Ressourcen; leiht sie, solange sie lebt.
pub struct Group<'a, 'res> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_group,
    /// aus einem Pool: freigeben macht der Pool
    pooled: bool,
    _layout: std::rc::Rc<LayoutInner>,
    _res: PhantomData<(&'a Context, &'res ())>,
}

impl Drop for Group<'_, '_> {
    fn drop(&mut self) {
        if !self.pooled {
            self.shared.settle();
            unsafe { (self.shared.t().group_destroy)(self.raw) };
        }
    }
}

/// Fence: wird erreicht, wenn die Befehlsliste fertig ist, die sie signalisiert.
pub struct Fence<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_fence,
    _ctx: PhantomData<&'a Context>,
}

impl Fence<'_> {
    /// true = erreicht, false = noch nicht; Fehler, wenn sie nie abgeschickt wurde.
    pub fn status(&self) -> Result<bool, Error> {
        let s = unsafe { (self.shared.t().fence_status)(self.raw) };
        if s.code == sys::NHAL_ERR_BUSY {
            return Ok(false);
        }
        check(s).map(|_| true)
    }
    /// Wartet bis zu timeout_ns; true = erreicht.
    pub fn wait(&self, timeout_ns: u64) -> Result<bool, Error> {
        let s = unsafe { (self.shared.t().fence_wait)(self.raw, timeout_ns) };
        if s.code == sys::NHAL_ERR_BUSY {
            return Ok(false);
        }
        check(s).map(|_| true)
    }
    /// Zurück auf „nie abgeschickt“.
    pub fn reset(&mut self) {
        unsafe { (self.shared.t().fence_reset)(self.raw) }
    }
}

impl Drop for Fence<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().fence_destroy)(self.raw) };
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Dimension {
    /// 2D (bei Views: wie die Textur)
    #[default]
    Default,
    D2,
    D2Array,
    /// 6 Layer: +X, −X, +Y, −Y, +Z, −Z
    Cube,
}

/// Vollständige Textur-Beschreibung für `Gpu::texture_with`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TextureDesc {
    pub width: u32,
    pub height: u32,
    pub format: Format,
    pub usage: u32,
    /// 1 oder 4
    pub sample_count: u32,
    pub mip_levels: u32,
    pub array_layers: u32,
    pub dimension: Dimension,
}

impl Default for TextureDesc {
    fn default() -> Self {
        TextureDesc {
            width: 1,
            height: 1,
            format: Format::Rgba8Unorm,
            usage: texture_usage::SAMPLED,
            sample_count: 1,
            mip_levels: 1,
            array_layers: 1,
            dimension: Dimension::Default,
        }
    }
}

/// Ausschnitt einer Textur für `Texture::view`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ViewDesc {
    /// None = wie die Textur; sonst nur das sRGB-/UNORM-Gegenstück
    pub format: Option<Format>,
    pub dimension: Dimension,
    pub base_mip: u32,
    pub mip_count: u32,
    pub base_layer: u32,
    pub layer_count: u32,
}

/// Sicht auf eine Textur; leiht sie, solange sie lebt. Lässt sich wie eine Textur verwenden.
pub struct TextureView<'t, 'a> {
    texture: Texture<'a>,
    _parent: PhantomData<&'t Texture<'a>>,
}

impl<'a> std::ops::Deref for TextureView<'_, 'a> {
    type Target = Texture<'a>;
    fn deref(&self) -> &Texture<'a> {
        &self.texture
    }
}

impl<'a> Texture<'a> {
    /// Ganze Stufe `mip` eines Layers; Größe der Stufe: max(1, width >> mip).
    pub fn write_level(&self, mip: u32, layer: u32, data: &[u8], bytes_per_row: u32) -> Result<(), Error> {
        let h = (self.height >> mip).max(1);
        if (data.len() as u64) < bytes_per_row as u64 * h as u64 {
            return Err(Error { code: Code::InvalidArgument, feature: Some(GfxDevice::NAME.to_string()), reason: "zu wenig Daten für die Stufe".to_string() });
        }
        check(unsafe { (self.shared.t().texture_write_level)(self.raw, mip, layer, data.as_ptr().cast(), bytes_per_row) })
    }
    /// Sicht auf Mip-Stufen oder Layer (keine Oberflächen-Textur, kein MSAA, keine View einer View).
    pub fn view(&self, d: &ViewDesc) -> Result<TextureView<'_, 'a>, Error> {
        let raw_d = sys::nhal_gfx_view_desc {
            format: d.format.map_or(0, |f| f as c_int),
            dimension: d.dimension as c_int,
            base_mip: d.base_mip,
            mip_count: d.mip_count,
            base_layer: d.base_layer,
            layer_count: d.layer_count,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.shared.t().texture_view_create)(self.raw, &raw_d, &mut raw) })?;
        let w = (self.width >> d.base_mip).max(1);
        let h = (self.height >> d.base_mip).max(1);
        Ok(TextureView {
            texture: Texture { shared: self.shared.clone(), raw, owned: true, width: w, height: h, _ctx: PhantomData },
            _parent: PhantomData,
        })
    }
}

impl<'a> Gpu<'a> {
    pub fn texture_with(&self, d: &TextureDesc) -> Result<Texture<'a>, Error> {
        let raw_d = sys::nhal_gfx_texture_desc {
            width: d.width,
            height: d.height,
            format: d.format as c_int,
            usage: d.usage,
            sample_count: d.sample_count,
            mip_levels: d.mip_levels,
            array_layers: d.array_layers,
            dimension: d.dimension as c_int,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().texture_create)(&raw_d, &mut raw) })?;
        Ok(Texture { shared: self.shared.clone(), raw, owned: true, width: d.width, height: d.height, _ctx: PhantomData })
    }
    /// Gruppen-Layout; `stages` je Bindung: Bits wie NHAL_GFX_STAGE_* (1 Vertex, 2 Fragment, 4 Compute).
    pub fn group_layout(&self, bindings: &[(u32, BindingKind, u32)]) -> Result<GroupLayout<'a>, Error> {
        let b: Vec<sys::nhal_gfx_binding_desc> = bindings
            .iter()
            .map(|(slot, k, stages)| k.desc(*slot, *stages))
            .collect();
        let d = sys::nhal_gfx_group_layout_desc { binding_count: b.len() as u32, bindings: b.as_ptr() };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().group_layout_create)(&d, &mut raw) })?;
        Ok(GroupLayout { inner: std::rc::Rc::new(LayoutInner { shared: self.shared.clone(), raw }), _ctx: PhantomData })
    }
    /// Gruppe zu einem Layout; prüft Usage, Format und Ausrichtung sofort.
    pub fn group<'res>(&self, layout: &GroupLayout<'_>, entries: &[GroupEntry<'res>]) -> Result<Group<'a, 'res>, Error> {
        self.group_raw(layout, entries, std::ptr::null_mut())
    }

    fn group_raw<'res>(&self, layout: &GroupLayout<'_>, entries: &[GroupEntry<'res>], pool: *mut sys::nhal_gfx_group_pool) -> Result<Group<'a, 'res>, Error> {
        let e: Vec<sys::nhal_gfx_group_entry> = entries
            .iter()
            .map(|e| {
                let mut r = sys::nhal_gfx_group_entry {
                    slot: 0,
                    buffer: std::ptr::null_mut(),
                    offset: 0,
                    size: 0,
                    texture: std::ptr::null_mut(),
                    sampler: std::ptr::null_mut(),
                };
                match e {
                    GroupEntry::Buffer { slot, buffer, offset, size } => {
                        (r.slot, r.buffer, r.offset, r.size) = (*slot, buffer.raw, *offset, *size);
                    }
                    GroupEntry::Texture { slot, texture } => (r.slot, r.texture) = (*slot, texture.raw),
                    GroupEntry::Sampler { slot, sampler } => (r.slot, r.sampler) = (*slot, sampler.raw),
                }
                r
            })
            .collect();
        let d = sys::nhal_gfx_group_desc {
            layout: layout.inner.raw,
            entry_count: e.len() as u32,
            entries: e.as_ptr(),
            pool,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().group_create)(&d, &mut raw) })?;
        Ok(Group { shared: self.shared.clone(), raw, pooled: !pool.is_null(), _layout: layout.inner.clone(), _res: PhantomData })
    }
    pub fn fence(&self) -> Result<Fence<'a>, Error> {
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().fence_create)(&mut raw) })?;
        Ok(Fence { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }
}

impl<'r> Commands<'r> {
    /// Signalisiert die Fence, wenn diese Liste fertig ist (höchstens 8 je Liste).
    pub fn signal_fence(&mut self, fence: &'r Fence<'_>) {
        unsafe { (self.shared.t().commands_signal_fence)(self.raw, fence.raw) }
    }
    /// Füllt Stufe 1.. aller Layer aus Stufe 0; Farbtextur mit SAMPLED | RENDER_TARGET, keine View.
    pub fn generate_mipmaps(&mut self, texture: &'r Texture<'_>) {
        unsafe { (self.shared.t().commands_generate_mipmaps)(self.raw, texture.raw) }
    }
}

impl std::fmt::Debug for GroupLayout<'_> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("GroupLayout")
    }
}

/* ── gfx.device: Abfragen, Pools, gemappte Puffer, voller Render-Pass ───── */

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum QueryKind {
    /// Zahl der Samples, die den Tiefentest bestehen
    Occlusion = 1,
    /// GPU-Zeit in Ticks (`GpuInfo::timestamp_period`)
    Timestamp,
}

pub struct QuerySet<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_query_set,
    _ctx: PhantomData<&'a Context>,
}

impl Drop for QuerySet<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().query_set_destroy)(self.raw) };
    }
}

/// Pool für Gruppen, die alle auf einmal freigegeben werden (etwa pro Frame).
pub struct GroupPool<'a> {
    shared: std::rc::Rc<GpuShared>,
    raw: *mut sys::nhal_gfx_group_pool,
    _ctx: PhantomData<&'a Context>,
}

impl GroupPool<'_> {
    /// Gibt alle Gruppen des Pools frei; keine darf mehr geliehen sein (prüft der Compiler).
    pub fn reset(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().group_pool_reset)(self.raw) }
    }
}

impl Drop for GroupPool<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.shared.t().group_pool_destroy)(self.raw) };
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum MipFilter {
    /// nur die erste Stufe
    #[default]
    None,
    Nearest,
    Linear,
}

/// Sampler mit allen Optionen.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SamplerDesc {
    pub linear: bool,
    pub repeat: bool,
    pub mip: MipFilter,
    /// Some = Vergleichs-Sampler (Bindung ComparisonSampler)
    pub compare: Option<Compare>,
    /// 0/1 = aus, 2–16; verlangt linear und MipFilter::Linear
    pub max_anisotropy: u32,
}

/// Farbziel eines Render-Passes.
#[derive(Clone, Copy)]
pub struct ColorAttachment<'r> {
    pub texture: &'r Texture<'r>,
    /// nur bei MSAA
    pub resolve: Option<&'r Texture<'r>>,
    /// Some = löschen, None = behalten
    pub clear: Option<[f32; 4]>,
    /// false = verwerfen (lohnt bei MSAA mit resolve)
    pub store: bool,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ResolveMode {
    #[default]
    None,
    Sample0,
    Min,
    Max,
}

/// Tiefe/Stencil eines Render-Passes.
#[derive(Clone, Copy)]
pub struct DepthAttachment<'r> {
    pub texture: &'r Texture<'r>,
    /// Some = löschen, None = behalten
    pub clear: Option<f32>,
    pub store: bool,
    /// nur Depth24Stencil8: Some = löschen
    pub clear_stencil: Option<u32>,
    /// MSAA-Tiefe auflösen (siehe `Gpu::depth_resolve_support`)
    pub resolve: Option<(&'r Texture<'r>, ResolveMode, ResolveMode)>,
}

/// Voller Render-Pass: bis zu 8 Farbziele, Tiefe/Stencil, Occlusion, Zeitstempel.
#[derive(Clone, Copy, Default)]
pub struct RenderPassDesc<'a, 'r> {
    pub colors: &'a [ColorAttachment<'r>],
    pub depth: Option<DepthAttachment<'r>>,
    pub occlusion: Option<&'r QuerySet<'r>>,
    /// (Set, Index Anfang, Index Ende)
    pub timestamps: Option<(&'r QuerySet<'r>, u32, u32)>,
}

impl<'a> Gpu<'a> {
    pub fn query_set(&self, kind: QueryKind, count: u32) -> Result<QuerySet<'a>, Error> {
        let d = sys::nhal_gfx_query_set_desc { kind: kind as c_int, count };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().query_set_create)(&d, &mut raw) })?;
        Ok(QuerySet { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }
    pub fn group_pool(&self, max_groups: u32) -> Result<GroupPool<'a>, Error> {
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().group_pool_create)(&max_groups, &mut raw) })?;
        Ok(GroupPool { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }
    /// Gruppe aus einem Pool; lebt bis zum nächsten `reset` des Pools.
    pub fn group_in_pool<'res>(&self, pool: &'res GroupPool<'_>, layout: &GroupLayout<'_>, entries: &[GroupEntry<'res>]) -> Result<Group<'a, 'res>, Error> {
        self.group_raw(layout, entries, pool.raw)
    }
    pub fn sampler_ex(&self, d: &SamplerDesc) -> Result<Sampler<'a>, Error> {
        let r = sys::nhal_gfx_sampler_desc {
            filter: d.linear as c_int,
            address: d.repeat as c_int,
            mip_filter: d.mip as c_int,
            compare_enable: d.compare.is_some(),
            compare: d.compare.map_or(0, |c| c as c_int),
            max_anisotropy: d.max_anisotropy,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.t().sampler_create)(&r, &mut raw) })?;
        Ok(Sampler { shared: self.shared.clone(), raw, _ctx: PhantomData })
    }
    /// Bits für Tiefen-/Stencil-Resolve (siehe gfx/device.h); 0 = keins.
    pub fn depth_resolve_support(&self) -> u32 {
        unsafe { (self.t().depth_resolve_support)() }
    }
    /// Was das Gerät mit dem Format kann (Bits aus `format_support`); 0 = gar nicht.
    pub fn format_support(&self, format: Format) -> u32 {
        unsafe { (self.t().format_support)(format as c_int) }
    }
}

impl Buffer<'_> {
    fn mapped(&self) -> Result<*mut u8, Error> {
        let p = unsafe { (self.shared.t().buffer_mapped)(self.raw) };
        if p.is_null() {
            return Err(missing(GfxDevice::NAME, "Mapping (Usage HOST_VISIBLE)"));
        }
        Ok(p.cast())
    }
    /// Schreibt direkt in einen HOST_VISIBLE-Puffer. Liest die GPU gerade daraus, vorher auf
    /// ihre Seriennummer warten (`Gpu::wait`).
    pub fn write_mapped(&self, offset: u64, data: &[u8]) -> Result<(), Error> {
        let p = self.mapped()?;
        if offset.checked_add(data.len() as u64).is_none_or(|e| e > self.size) {
            return Err(Error { code: Code::InvalidArgument, feature: Some(GfxDevice::NAME.to_string()), reason: "außerhalb des Puffers".to_string() });
        }
        unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), p.add(offset as usize), data.len()) };
        Ok(())
    }
    /// Liest direkt aus einem HOST_VISIBLE-Puffer (nach Abschluss der schreibenden Arbeit).
    pub fn read_mapped(&self, offset: u64, len: usize) -> Result<Vec<u8>, Error> {
        let p = self.mapped()?;
        if offset.checked_add(len as u64).is_none_or(|e| e > self.size) {
            return Err(Error { code: Code::InvalidArgument, feature: Some(GfxDevice::NAME.to_string()), reason: "außerhalb des Puffers".to_string() });
        }
        let mut v = vec![0u8; len];
        unsafe { std::ptr::copy_nonoverlapping(p.add(offset as usize), v.as_mut_ptr(), len) };
        Ok(v)
    }
}

impl<'r> Commands<'r> {
    /// Schreibt count u64-Werte ab first nach dst (Usage QUERY_RESOLVE, Offset Vielfaches von 256).
    pub fn resolve_queries(&mut self, set: &'r QuerySet<'_>, first: u32, count: u32, dst: &'r Buffer<'_>, dst_offset: u64) {
        unsafe { (self.shared.t().commands_resolve_queries)(self.raw, set.raw, first, count, dst.raw, dst_offset) }
    }

    /// Voller Render-Pass (MRT, Tiefe/Stencil, Occlusion, Zeitstempel).
    pub fn render_pass_ex(&mut self, d: &RenderPassDesc<'_, 'r>) -> Result<RenderPass<'_, 'r>, Error> {
        if d.colors.len() > sys::NHAL_GFX_MAX_COLOR_TARGETS {
            return Err(Error { code: Code::InvalidArgument, feature: Some(GfxDevice::NAME.to_string()), reason: "höchstens 8 Farbziele".to_string() });
        }
        let mut r: sys::nhal_gfx_render_pass_desc = unsafe { std::mem::zeroed() };
        r.color_count = d.colors.len() as u32;
        for (i, c) in d.colors.iter().enumerate() {
            r.colors[i] = sys::nhal_gfx_color_attachment {
                texture: c.texture.raw,
                resolve: c.resolve.map_or(std::ptr::null_mut(), |t| t.raw),
                load: c.clear.is_none() as c_int,
                store: (!c.store) as c_int,
                clear_color: c.clear.unwrap_or([0.0; 4]),
            };
        }
        r.clear_depth = 1.0;
        if let Some(z) = d.depth {
            r.depth = z.texture.raw;
            r.depth_load = z.clear.is_none() as c_int;
            r.depth_store = (!z.store) as c_int;
            r.clear_depth = z.clear.unwrap_or(1.0);
            r.stencil_load = z.clear_stencil.is_none() as c_int;
            r.stencil_store = (!z.store) as c_int;
            r.clear_stencil = z.clear_stencil.unwrap_or(0);
            if let Some((t, dm, sm)) = z.resolve {
                r.depth_resolve = t.raw;
                r.depth_resolve_mode = dm as c_int;
                r.stencil_resolve_mode = sm as c_int;
            }
        }
        r.occlusion = d.occlusion.map_or(std::ptr::null_mut(), |q| q.raw);
        if let Some((q, b, e)) = d.timestamps {
            (r.ts_set, r.ts_begin, r.ts_end) = (q.raw, b, e);
        }
        let p = unsafe { (self.shared.t().render_pass_begin)(self.raw, &r) };
        if p.is_null() {
            return Err(Error {
                code: Code::InvalidArgument,
                feature: Some(GfxDevice::NAME.to_string()),
                reason: "render_pass_begin fehlgeschlagen (Grund kommt beim submit)".to_string(),
            });
        }
        Ok(RenderPass { shared: &self.shared, raw: p, _res: PhantomData })
    }
}

/// Tiefentextur einer Oberfläche; gilt bis zum nächsten configure (die Leihe sorgt dafür).
pub struct SurfaceDepth<'s, 'a> {
    texture: Texture<'a>,
    _s: PhantomData<&'s ()>,
}

impl<'a> std::ops::Deref for SurfaceDepth<'_, 'a> {
    type Target = Texture<'a>;
    fn deref(&self) -> &Texture<'a> {
        &self.texture
    }
}

impl<'a> Surface<'a, '_> {
    /// Wie `configure_ex`, dazu eine Tiefentextur in der Größe der Oberfläche.
    pub fn configure_with_depth(&mut self, c: &SurfaceConfig, depth: Format) -> Result<(), Error> {
        self.shared.settle();
        let raw = raw_surface_config(c, depth as c_int);
        check(unsafe { (self.shared.t().surface_configure_ex)(self.raw, &raw) })?;
        self.size = (c.width, c.height);
        Ok(())
    }
    /// Tiefentextur aus `configure_with_depth`; None ohne.
    pub fn depth(&self) -> Option<SurfaceDepth<'_, 'a>> {
        let t = unsafe { (self.shared.t().surface_depth)(self.raw) };
        (!t.is_null()).then(|| SurfaceDepth {
            texture: Texture { shared: self.shared.clone(), raw: t, owned: false, width: self.size.0, height: self.size.1, _ctx: PhantomData },
            _s: PhantomData,
        })
    }
}

/* ── gfx.allocator ───────────────────────────────────────────────────────── */

pub struct GfxAllocator;
impl Feature for GfxAllocator {
    const NAME: &'static str = "gfx.allocator";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx_allocator_v1;
}

pub type HeapStats = sys::nhal_gfx_heap_stats;

/// Bereich (Puffer, Offset, Größe) aus einem Heap oder Ring; leiht seinen Allokator.
pub struct GpuRange<'h, 'a> {
    buffer: Buffer<'a>,
    raw: sys::nhal_gfx_range,
    _owner: PhantomData<&'h ()>,
}

impl<'a> GpuRange<'_, 'a> {
    /// Der Puffer dahinter; zusammen mit `offset` und `size` nutzen.
    pub fn buffer(&self) -> &Buffer<'a> {
        &self.buffer
    }
    pub fn offset(&self) -> u64 {
        self.raw.offset
    }
    pub fn size(&self) -> u64 {
        self.raw.size
    }
    /// Schreibt in den Bereich (Usage COPY_DST); data höchstens `size` Bytes.
    pub fn write(&self, data: &[u8]) -> Result<(), Error> {
        if data.len() as u64 > self.raw.size {
            return Err(Error { code: Code::InvalidArgument, feature: Some(GfxAllocator::NAME.to_string()), reason: "größer als der Bereich".to_string() });
        }
        self.buffer.write(self.raw.offset, data)
    }
}

fn range_buffer<'a>(shared: &std::rc::Rc<GpuShared>, r: &sys::nhal_gfx_range) -> Buffer<'a> {
    Buffer { shared: shared.clone(), raw: r.buffer, size: r.offset + r.size, owned: false, _ctx: PhantomData }
}

/// Heap für langlebige Bereiche; `Drop` wartet die GPU ab und gibt alle Blöcke frei.
pub struct GpuHeap<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_gfx_allocator_v1,
    raw: *mut sys::nhal_gfx_heap,
}

impl<'a> GpuHeap<'a> {
    /// align: Zweierpotenz 4..65536 (256 für Uniform-/Storage-Bindungen).
    pub fn alloc(&self, size: u64, align: u64) -> Result<GpuRange<'_, 'a>, Error> {
        let mut r = sys::nhal_gfx_range { buffer: std::ptr::null_mut(), offset: 0, size: 0, id: 0 };
        check(unsafe { (self.table.heap_alloc)(self.raw, size, align, &mut r) })?;
        Ok(GpuRange { buffer: range_buffer(&self.shared, &r), raw: r, _owner: PhantomData })
    }
    /// Sofort freigeben (die GPU darf den Bereich nicht mehr benutzen).
    pub fn free(&self, range: GpuRange<'_, 'a>) {
        unsafe { (self.table.heap_free)(self.raw, &range.raw) }
    }
    /// Freigeben, sobald die GPU `serial` erreicht hat.
    pub fn free_after(&self, range: GpuRange<'_, 'a>, serial: u64) {
        unsafe { (self.table.heap_free_after)(self.raw, &range.raw, serial) }
    }
    pub fn stats(&self) -> HeapStats {
        let mut s = HeapStats::default();
        unsafe { (self.table.heap_stats)(self.raw, &mut s) };
        s
    }
}

impl Drop for GpuHeap<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.table.heap_destroy)(self.raw) };
    }
}

/// Ring für Daten pro Frame.
pub struct GpuRing<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_gfx_allocator_v1,
    raw: *mut sys::nhal_gfx_ring,
}

impl<'a> GpuRing<'a> {
    /// `Code::Busy` = Ring voll (zu viele Frames in Flight oder zu klein).
    pub fn alloc(&self, size: u64, align: u64) -> Result<GpuRange<'_, 'a>, Error> {
        let mut r = sys::nhal_gfx_range { buffer: std::ptr::null_mut(), offset: 0, size: 0, id: 0 };
        check(unsafe { (self.table.ring_alloc)(self.raw, size, align, &mut r) })?;
        Ok(GpuRange { buffer: range_buffer(&self.shared, &r), raw: r, _owner: PhantomData })
    }
    /// Schließt den Frame ab; serial = Nummer des submit, das seine Daten nutzt.
    pub fn end_frame(&self, serial: u64) {
        unsafe { (self.table.ring_end_frame)(self.raw, serial) }
    }
    pub fn used(&self) -> u64 {
        unsafe { (self.table.ring_used)(self.raw) }
    }
}

impl Drop for GpuRing<'_> {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { (self.table.ring_destroy)(self.raw) };
    }
}

impl<'a> Gpu<'a> {
    /// Heap aus gfx.allocator; block_size 0 = 4 MiB, max_blocks 0 = unbegrenzt. None ohne das Feature.
    pub fn heap(&self, ctx: &'a Context, block_size: u64, usage: u32, max_blocks: u32) -> Option<Result<GpuHeap<'a>, Error>> {
        let table = ctx.table::<GfxAllocator>()?;
        let d = sys::nhal_gfx_heap_desc { block_size, usage, max_blocks };
        let mut raw = std::ptr::null_mut();
        Some(check(unsafe { (table.heap_create)(self.shared.table, &d, &mut raw) }).map(|_| GpuHeap { shared: self.shared.clone(), table, raw }))
    }
    /// Ring aus gfx.allocator; size Vielfaches von 256. None ohne das Feature.
    pub fn ring(&self, ctx: &'a Context, size: u64, usage: u32) -> Option<Result<GpuRing<'a>, Error>> {
        let table = ctx.table::<GfxAllocator>()?;
        let d = sys::nhal_gfx_ring_desc { size, usage };
        let mut raw = std::ptr::null_mut();
        Some(check(unsafe { (table.ring_create)(self.shared.table, &d, &mut raw) }).map(|_| GpuRing { shared: self.shared.clone(), table, raw }))
    }
}

/// Shader-Stufen für Bindungen (`NHAL_GFX_STAGE_*`).
pub mod stage {
    pub const VERTEX: u32 = 1 << 0;
    pub const FRAGMENT: u32 = 1 << 1;
    pub const COMPUTE: u32 = 1 << 2;
    /// nur mit gfx.mesh_shader
    pub const OBJECT: u32 = 1 << 3;
    /// nur mit gfx.mesh_shader
    pub const MESH: u32 = 1 << 4;
}

/* ── gfx.mesh_shader ─────────────────────────────────────────────────────── */

pub struct MeshShader;
impl Feature for MeshShader {
    const NAME: &'static str = "gfx.mesh_shader";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx_mesh_shader_v1;
}

/// Mesh-Pipeline: optional Object-(Task-)Stufe, Mesh-Stufe, Fragment.
#[derive(Clone, Copy)]
pub struct MeshPipelineDesc<'d> {
    /// None = ohne Object-Stufe
    pub object_entry: Option<&'d str>,
    pub mesh_entry: &'d str,
    pub fragment_entry: &'d str,
    /// (Slot, Art, Stufen aus `stage`)
    pub bindings: &'d [(u32, BindingKind, u32)],
    pub groups: [Option<&'d GroupLayout<'d>>; 3],
    pub constants_size: u32,
    /// leer = ein Ziel Rgba8Unorm
    pub colors: &'d [ColorTarget],
    /// None oder Depth32Float
    pub depth_format: Option<Format>,
    pub depth_write: bool,
    pub depth_compare: Compare,
    pub cull: Cull,
    pub front_face_cw: bool,
    pub sample_count: u32,
    pub object_threads: [u32; 3],
    pub mesh_threads: [u32; 3],
    /// Nutzlast von Object an Mesh, höchstens 16384
    pub payload_bytes: u32,
}

impl Default for MeshPipelineDesc<'_> {
    fn default() -> Self {
        MeshPipelineDesc {
            object_entry: None,
            mesh_entry: "msh",
            fragment_entry: "frag",
            bindings: &[],
            groups: [None, None, None],
            constants_size: 0,
            colors: &[],
            depth_format: None,
            depth_write: true,
            depth_compare: Compare::Less,
            cull: Cull::None,
            front_face_cw: false,
            sample_count: 1,
            object_threads: [1, 1, 1],
            mesh_threads: [1, 1, 1],
            payload_bytes: 0,
        }
    }
}

/// Zugang zu gfx.mesh_shader; Pipelines sind normale `Pipeline`s (in einem Render-Pass setzen).
pub struct GpuMesh<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_gfx_mesh_shader_v1,
}

impl<'a> GpuMesh<'a> {
    pub fn pipeline(&self, shader: &Shader<'_>, d: &MeshPipelineDesc<'_>) -> Result<Pipeline<'a>, Error> {
        if d.colors.len() > sys::NHAL_GFX_MAX_COLOR_TARGETS {
            return Err(Error { code: Code::InvalidArgument, feature: Some(MeshShader::NAME.to_string()), reason: "höchstens 8 Farbziele".to_string() });
        }
        let b: Vec<sys::nhal_gfx_binding_desc> = d.bindings.iter().map(|(slot, k, st)| k.desc(*slot, *st)).collect();
        let oe = d.object_entry.map(c_path).transpose()?;
        let (me, fe) = (c_path(d.mesh_entry)?, c_path(d.fragment_entry)?);
        let mut colors = [sys::nhal_gfx_color_target::default(); sys::NHAL_GFX_MAX_COLOR_TARGETS];
        colors[0].format = Format::Rgba8Unorm as c_int;
        for (i, c) in d.colors.iter().enumerate() {
            colors[i] = sys::nhal_gfx_color_target { format: c.format as c_int, blend: c.blend as c_int, write_mask: c.write_mask };
        }
        let raw_desc = sys::nhal_gfx_mesh_pipeline_desc {
            shader: shader.raw,
            object_entry: oe.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
            mesh_entry: me.as_ptr(),
            fragment_entry: fe.as_ptr(),
            binding_count: b.len() as u32,
            bindings: b.as_ptr(),
            groups: d.groups.map(|g| g.map_or(std::ptr::null(), |g| g.inner.raw.cast_const().cast())),
            constants_size: d.constants_size,
            color_count: d.colors.len().max(1) as u32,
            colors,
            depth_format: d.depth_format.map_or(0, |f| f as c_int),
            depth_test: d.depth_format.is_some(),
            depth_write: d.depth_format.is_some() && d.depth_write,
            depth_compare: d.depth_compare as c_int,
            cull: d.cull as c_int,
            front_face: d.front_face_cw as c_int,
            sample_count: d.sample_count,
            object_threads: d.object_threads,
            mesh_threads: d.mesh_threads,
            payload_bytes: d.payload_bytes,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.pipeline_create)(&raw_desc, &mut raw) })?;
        let layouts = d.groups.iter().flatten().map(|g| g.inner.clone()).collect();
        Ok(Pipeline { shared: self.shared.clone(), raw, _layouts: layouts, _ctx: PhantomData })
    }
    /// Mit Object-Stufe: Object-Gruppen; ohne: Mesh-Gruppen. Mesh-Pipeline vorher setzen.
    pub fn draw(&self, pass: &mut RenderPass<'_, '_>, x: u32, y: u32, z: u32) {
        unsafe { (self.table.draw)(pass.raw, x, y, z) }
    }
}

/* ── gfx.raytracing ──────────────────────────────────────────────────────── */

pub struct Raytracing;
impl Feature for Raytracing {
    const NAME: &'static str = "gfx.raytracing";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx_raytracing_v1;
}

struct AccelInner {
    shared: std::rc::Rc<GpuShared>,
    table: *const sys::nhal_gfx_raytracing_v1,
    raw: *mut sys::nhal_gfx_accel,
}

impl Drop for AccelInner {
    fn drop(&mut self) {
        self.shared.settle();
        unsafe { ((*self.table).accel_destroy)(self.raw) };
    }
}

/// BLAS oder TLAS. Eine BLAS leiht ihre Puffer ('b); eine TLAS hält die BLAS ihres letzten Baus am Leben.
pub struct Accel<'b> {
    inner: std::rc::Rc<AccelInner>,
    tlas: bool,
    built_from: std::cell::RefCell<Vec<std::rc::Rc<AccelInner>>>,
    _buffers: PhantomData<&'b ()>,
}

impl std::fmt::Debug for Accel<'_> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(if self.tlas { "Accel(TLAS)" } else { "Accel(BLAS)" })
    }
}

/// Geometrie einer BLAS.
pub enum BlasGeometry<'b> {
    /// je Vertex drei f32 (x, y, z); indices None = je drei Vertices ein Dreieck
    Triangles {
        vertices: &'b Buffer<'b>,
        vertex_offset: u64,
        vertex_stride: u32,
        vertex_count: u32,
        /// (Puffer, Offset, uint32)
        indices: Option<(&'b Buffer<'b>, u64, bool)>,
        triangle_count: u32,
    },
    /// je Box sechs f32 (min x, y, z, max x, y, z); Usage VERTEX
    Aabbs { buffer: &'b Buffer<'b>, offset: u64, stride: u32, count: u32 },
}

/// Instanz einer TLAS: BLAS, 3×4-Transformation zeilenweise, Maske (0 = 0xFF).
#[derive(Clone, Copy)]
pub struct Instance<'r> {
    pub blas: &'r Accel<'r>,
    pub transform: [f32; 12],
    pub mask: u32,
}

impl Instance<'_> {
    pub const IDENTITY: [f32; 12] = [1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.];
}

/// Zugang zu gfx.raytracing.
pub struct GpuRaytracing<'a> {
    shared: std::rc::Rc<GpuShared>,
    table: &'a sys::nhal_gfx_raytracing_v1,
}

impl<'a> GpuRaytracing<'a> {
    fn accel<'b>(&self, raw: *mut sys::nhal_gfx_accel, tlas: bool) -> Accel<'b> {
        Accel {
            inner: std::rc::Rc::new(AccelInner { shared: self.shared.clone(), table: self.table, raw }),
            tlas,
            built_from: Default::default(),
            _buffers: PhantomData,
        }
    }
    fn has_ex(&self) -> Result<(), Error> {
        if (self.table.struct_size as usize) < std::mem::size_of::<sys::nhal_gfx_raytracing_v1>() {
            return Err(Error { code: Code::Unsupported, feature: Some(Raytracing::NAME.to_string()), reason: "Refit und eigene IDs fehlen in dieser Version".to_string() });
        }
        Ok(())
    }
    /// Legt eine BLAS an; ihr Inhalt kommt mit `build_blas`. opaque: keine Any-Hit-Prüfung.
    pub fn blas<'b>(&self, geometry: &BlasGeometry<'b>, opaque: bool, allow_update: bool) -> Result<Accel<'b>, Error> {
        let mut d = sys::nhal_gfx_blas_desc {
            vertices: std::ptr::null_mut(),
            vertex_offset: 0,
            vertex_stride: 0,
            vertex_count: 0,
            indices: std::ptr::null_mut(),
            index_offset: 0,
            index_format: 0,
            triangle_count: 0,
            opaque,
            allow_update,
            aabbs: std::ptr::null_mut(),
            aabb_offset: 0,
            aabb_stride: 0,
            aabb_count: 0,
        };
        match *geometry {
            BlasGeometry::Triangles { vertices, vertex_offset, vertex_stride, vertex_count, indices, triangle_count } => {
                d.vertices = vertices.raw;
                d.vertex_offset = vertex_offset;
                d.vertex_stride = vertex_stride;
                d.vertex_count = vertex_count;
                d.triangle_count = triangle_count;
                if let Some((b, o, u32_)) = indices {
                    d.indices = b.raw;
                    d.index_offset = o;
                    d.index_format = u32_ as c_int;
                }
            }
            BlasGeometry::Aabbs { buffer, offset, stride, count } => {
                d.aabbs = buffer.raw;
                d.aabb_offset = offset;
                d.aabb_stride = stride;
                d.aabb_count = count;
            }
        }
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.blas_create)(&d, &mut raw) })?;
        Ok(self.accel(raw, false))
    }
    /// TLAS für bis zu max_instances (1..65536) Instanzen.
    pub fn tlas(&self, max_instances: u32, allow_update: bool) -> Result<Accel<'static>, Error> {
        let d = sys::nhal_gfx_tlas_desc { max_instances, allow_update };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.tlas_create)(&d, &mut raw) })?;
        Ok(self.accel(raw, true))
    }
    /// Baut die BLAS (außerhalb eines Passes; Fehler kommen beim Submit).
    pub fn build_blas<'r>(&self, c: &mut Commands<'r>, blas: &'r Accel<'_>) {
        unsafe { (self.table.commands_build_blas)(c.raw, blas.inner.raw) }
    }
    /// Liest die Vertices neu (nur mit allow_update, nach dem ersten Bau).
    pub fn refit_blas<'r>(&self, c: &mut Commands<'r>, blas: &'r Accel<'_>) -> Result<(), Error> {
        self.has_ex()?;
        unsafe { (self.table.commands_refit_blas)(c.raw, blas.inner.raw) };
        Ok(())
    }
    fn instances(tlas: &Accel<'_>, instances: &[Instance<'_>]) -> Vec<sys::nhal_gfx_instance> {
        *tlas.built_from.borrow_mut() = instances.iter().map(|i| i.blas.inner.clone()).collect();
        instances.iter().map(|i| sys::nhal_gfx_instance { blas: i.blas.inner.raw, transform: i.transform, mask: i.mask }).collect()
    }
    /// Baut die TLAS aus Instanzen; Instanz-ID = Position.
    pub fn build_tlas<'r>(&self, c: &mut Commands<'r>, tlas: &'r Accel<'_>, instances: &[Instance<'_>]) {
        let v = Self::instances(tlas, instances);
        unsafe { (self.table.commands_build_tlas)(c.raw, tlas.inner.raw, v.as_ptr(), v.len() as u32) }
    }
    /// Wie `build_tlas`, mit eigenen IDs (je 0..0xFFFFFF) und/oder Refit (allow_update, gleiche Zahl und BLAS).
    pub fn build_tlas_ex<'r>(&self, c: &mut Commands<'r>, tlas: &'r Accel<'_>, instances: &[Instance<'_>], ids: Option<&[u32]>, refit: bool) -> Result<(), Error> {
        self.has_ex()?;
        if ids.is_some_and(|i| i.len() != instances.len()) {
            return Err(Error { code: Code::InvalidArgument, feature: Some(Raytracing::NAME.to_string()), reason: "je Instanz eine ID".to_string() });
        }
        let v = Self::instances(tlas, instances);
        let b = sys::nhal_gfx_tlas_build {
            struct_size: std::mem::size_of::<sys::nhal_gfx_tlas_build>() as u32,
            instances: v.as_ptr(),
            count: v.len() as u32,
            instance_ids: ids.map_or(std::ptr::null(), |i| i.as_ptr()),
            refit,
        };
        unsafe { (self.table.commands_build_tlas_ex)(c.raw, tlas.inner.raw, &b) };
        Ok(())
    }
    /// TLAS im Compute-Pass binden (Slot mit `BindingKind::AccelerationStructure`).
    pub fn set_tlas<'r>(&self, pass: &mut ComputePass<'_, 'r>, slot: u32, tlas: &'r Accel<'_>) {
        unsafe { (self.table.pass_set_tlas)(pass.raw, slot, tlas.inner.raw) }
    }
    /// TLAS im Render-Pass binden.
    pub fn set_tlas_render<'r>(&self, pass: &mut RenderPass<'_, 'r>, slot: u32, tlas: &'r Accel<'_>) {
        unsafe { (self.table.pass_set_tlas)(pass.raw, slot, tlas.inner.raw) }
    }
}

/* ── gfx.buffer_address, gfx.atomics64 ───────────────────────────────────── */

pub struct BufferAddress;
impl Feature for BufferAddress {
    const NAME: &'static str = "gfx.buffer_address";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx_buffer_address_v1;
}

/// 64-Bit-Min/Max in Shadern (`nhal_atomic_max_u64`/`nhal_atomic_min_u64` aus nhal.slangh); keine eigenen Aufrufe.
pub struct Atomics64;
impl Feature for Atomics64 {
    const NAME: &'static str = "gfx.atomics64";
    const VERSION: u32 = 1;
    type Table = sys::nhal_gfx_atomics64_v1;
}

/// Zugang zu gfx.buffer_address: GPU-Adressen (uint64) für Zeiger in Shadern (Metal, Vulkan).
pub struct GpuAddress<'a> {
    table: &'a sys::nhal_gfx_buffer_address_v1,
}

impl GpuAddress<'_> {
    /// GPU-Adresse von Byte 0; gilt, solange der Puffer lebt.
    pub fn address(&self, b: &Buffer<'_>) -> u64 {
        unsafe { (self.table.address)(b.raw) }
    }
    /// Puffer, den Shader im Compute-Pass nur über die Adresse erreichen (Metal braucht das).
    pub fn use_compute<'r>(&self, pass: &mut ComputePass<'_, 'r>, b: &'r Buffer<'_>, write: bool) {
        unsafe { (self.table.pass_use)(pass.raw, b.raw, write) }
    }
    /// Wie `use_compute`, im Render-Pass.
    pub fn use_render<'r>(&self, pass: &mut RenderPass<'_, 'r>, b: &'r Buffer<'_>, write: bool) {
        unsafe { (self.table.pass_use)(pass.raw, b.raw, write) }
    }
}

impl<'a> Gpu<'a> {
    /// gfx.buffer_address, falls aktiv (Metal ab macOS 13, Vulkan mit bufferDeviceAddress).
    pub fn address(&self, ctx: &'a Context) -> Option<GpuAddress<'a>> {
        ctx.table::<BufferAddress>().map(|table| GpuAddress { table })
    }
    /// true, wenn gfx.atomics64 aktiv ist (Metal ab Apple8, Vulkan, D3D12 ab SM 6.6).
    pub fn atomics64(&self, ctx: &Context) -> bool {
        ctx.table::<Atomics64>().is_some()
    }
    /// gfx.mesh_shader, falls aktiv (die GPU muss Mesh-Shader können).
    pub fn mesh(&self, ctx: &'a Context) -> Option<GpuMesh<'a>> {
        ctx.table::<MeshShader>().map(|table| GpuMesh { shared: self.shared.clone(), table })
    }
    /// gfx.raytracing, falls aktiv (die GPU muss Raytracing können).
    pub fn raytracing(&self, ctx: &'a Context) -> Option<GpuRaytracing<'a>> {
        ctx.table::<Raytracing>().map(|table| GpuRaytracing { shared: self.shared.clone(), table })
    }
}

/* ── sys.random ─────────────────────────────────────────────────────────── */

pub struct SysRandom;
impl Feature for SysRandom {
    const NAME: &'static str = "sys.random";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_random_v1;
}

/// Sichere Zufallszahlen aus der Quelle des Systems (sys.random).
#[derive(Clone, Copy)]
pub struct Random<'a> {
    table: &'a sys::nhal_sys_random_v1,
}

impl Random<'_> {
    pub fn fill(&self, buffer: &mut [u8]) -> Result<(), Error> {
        check(unsafe { (self.table.fill)(buffer.as_mut_ptr().cast(), buffer.len()) })
    }
    /// Gleichverteilt in 0 … bound − 1 (bound > 0).
    pub fn below(&self, bound: u64) -> Result<u64, Error> {
        let mut v = 0u64;
        check(unsafe { (self.table.below)(bound, &mut v) })?;
        Ok(v)
    }
}

/* ── time.calendar ──────────────────────────────────────────────────────── */

pub struct TimeCalendar;
impl Feature for TimeCalendar {
    const NAME: &'static str = "time.calendar";
    const VERSION: u32 = 1;
    type Table = sys::nhal_time_calendar_v1;
}

/// Datum und Uhrzeit mit Wochentag (1 = Montag), Tag im Jahr und Abstand zu UTC.
pub type DateTime = sys::nhal_datetime;

/// Kalenderzeit (time.calendar): Unix-Zeit in Nanosekunden und zurück.
#[derive(Clone, Copy)]
pub struct Calendar<'a> {
    table: &'a sys::nhal_time_calendar_v1,
}

impl Calendar<'_> {
    /// Jetzt als Nanosekunden seit 1970-01-01 UTC (Systemuhr, kann springen).
    pub fn now(&self) -> Result<i64, Error> {
        let mut v = 0i64;
        check(unsafe { (self.table.now)(&mut v) })?;
        Ok(v)
    }
    pub fn to_utc(&self, unix_ns: i64) -> Result<DateTime, Error> {
        let mut d = DateTime::default();
        check(unsafe { (self.table.to_utc)(unix_ns, &mut d) })?;
        Ok(d)
    }
    pub fn to_local(&self, unix_ns: i64) -> Result<DateTime, Error> {
        let mut d = DateTime::default();
        check(unsafe { (self.table.to_local)(unix_ns, &mut d) })?;
        Ok(d)
    }
    /// Aus Jahr, Monat, Tag, Uhrzeit, Nanosekunde und `utc_offset_s`; Wochentag und Tag im Jahr zählen nicht.
    pub fn from_fields(&self, fields: &DateTime) -> Result<i64, Error> {
        let mut v = 0i64;
        check(unsafe { (self.table.from_fields)(fields, &mut v) })?;
        Ok(v)
    }
}

/* ── sys.stop_request ───────────────────────────────────────────────────── */

pub struct SysStopRequest;
impl Feature for SysStopRequest {
    const NAME: &'static str = "sys.stop_request";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_stop_request_v1;
}

/// Gründe für `StopRequests` (Bits wie NHAL_STOP_*).
pub mod stop_reasons {
    pub const TERMINATE: u32 = 1 << 0;
    pub const INTERRUPT: u32 = 1 << 1;
    pub const HANGUP: u32 = 1 << 2;
    pub const CLOSE: u32 = 1 << 3;
    pub const LOGOFF: u32 = 1 << 4;
    pub const SHUTDOWN: u32 = 1 << 5;
}

/// Bitten ums Beenden abfangen (sys.stop_request).
#[derive(Clone, Copy)]
pub struct StopRequests<'a> {
    table: &'a sys::nhal_sys_stop_request_v1,
}

impl StopRequests<'_> {
    /// Gründe, die diese Plattform melden kann (`stop_reasons::*`).
    pub fn supported(&self) -> u32 {
        unsafe { (self.table.supported)() }
    }
    pub fn enable(&self, reasons: u32) -> Result<(), Error> {
        check(unsafe { (self.table.enable)(reasons) })
    }
    pub fn disable(&self, reasons: u32) -> Result<(), Error> {
        check(unsafe { (self.table.disable)(reasons) })
    }
    /// Angekommene Gründe abholen; 0 = keine.
    pub fn take(&self) -> Result<u32, Error> {
        let mut r = 0u32;
        check(unsafe { (self.table.take)(&mut r) })?;
        Ok(r)
    }
    /// Warten; `None` = Zeit um.
    pub fn wait(&self, timeout_ns: u64) -> Result<Option<u32>, Error> {
        let mut r = 0u32;
        match check(unsafe { (self.table.wait)(timeout_ns, &mut r) }) {
            Ok(()) => Ok(Some(r)),
            Err(e) if e.code == Code::Busy => Ok(None),
            Err(e) => Err(e),
        }
    }
}

/* ── sys.library ────────────────────────────────────────────────────────── */

pub struct SysLibrary;
impl Feature for SysLibrary {
    const NAME: &'static str = "sys.library";
    const VERSION: u32 = 1;
    type Table = sys::nhal_sys_library_v1;
}

/// Bibliotheken zur Laufzeit laden (sys.library).
#[derive(Clone, Copy)]
pub struct Libraries<'a> {
    table: &'a sys::nhal_sys_library_v1,
}

impl<'a> Libraries<'a> {
    pub fn open(&self, path: &str) -> Result<Library<'a>, Error> {
        let p = c_path(path)?;
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.open)(p.as_ptr(), &mut raw) })?;
        Ok(Library { table: self.table, raw })
    }
    /// Dateiname der Plattform zu einem Grundnamen ("plugin" → "libplugin.dylib", "plugin.dll", …).
    pub fn file_name(&self, base: &str) -> Result<String, Error> {
        let b = c_path(base)?;
        let mut buf = vec![0u8; 256];
        let mut len = 0usize;
        let st = unsafe { (self.table.file_name)(b.as_ptr(), buf.as_mut_ptr().cast(), buf.len(), &mut len) };
        if st.code == sys::NHAL_ERR_INVALID_ARGUMENT && len + 1 > buf.len() {
            buf.resize(len + 1, 0);
            check(unsafe { (self.table.file_name)(b.as_ptr(), buf.as_mut_ptr().cast(), buf.len(), &mut len) })?;
        } else {
            check(st)?;
        }
        buf.truncate(len);
        Ok(String::from_utf8_lossy(&buf).into_owned())
    }
}

/// Geladene Bibliothek; `Drop` entlädt sie (Zeiger aus `symbol` werden dann ungültig).
pub struct Library<'a> {
    table: &'a sys::nhal_sys_library_v1,
    raw: *mut sys::nhal_library,
}

impl Library<'_> {
    /// Adresse eines exportierten Symbols. Der Aufrufer wandelt sie selbst in den richtigen Typ.
    pub fn symbol(&self, name: &str) -> Result<*mut std::os::raw::c_void, Error> {
        let n = c_path(name)?;
        let mut p = std::ptr::null_mut();
        check(unsafe { (self.table.symbol)(self.raw, n.as_ptr(), &mut p) })?;
        Ok(p)
    }
}

impl Drop for Library<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

/* ── net.poll ───────────────────────────────────────────────────────────── */

pub struct NetPoll;
impl Feature for NetPoll {
    const NAME: &'static str = "net.poll";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_poll_v1;
}

/// Ereignis aus `Poller::wait`: der Schlüssel aus `add_*` und was bereit ist.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PollEvent {
    pub key: usize,
    pub readable: bool,
    pub writable: bool,
    pub error: bool,
}

/// Auf viele Sockets zugleich warten (net.poll).
#[derive(Clone, Copy)]
pub struct Polls<'a> {
    table: &'a sys::nhal_net_poll_v1,
}

impl<'a> Polls<'a> {
    pub fn create(&self) -> Result<Poller<'a>, Error> {
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.create)(&mut raw) })?;
        Ok(Poller { table: self.table, raw })
    }
}

fn poll_bits(readable: bool, writable: bool) -> u32 {
    (if readable { sys::NHAL_POLL_READABLE } else { 0 }) | (if writable { sys::NHAL_POLL_WRITABLE } else { 0 })
}

/// Menge beobachteter Sockets; `Drop` gibt sie frei (die Sockets bleiben offen).
pub struct Poller<'a> {
    table: &'a sys::nhal_net_poll_v1,
    raw: *mut sys::nhal_net_poller,
}

/// Weckt ein `Poller::wait` aus einem anderen Thread.
#[derive(Clone, Copy)]
pub struct PollWaker<'p> {
    table: &'p sys::nhal_net_poll_v1,
    raw: *mut sys::nhal_net_poller,
}
unsafe impl Send for PollWaker<'_> {}
unsafe impl Sync for PollWaker<'_> {}

impl PollWaker<'_> {
    pub fn wake(&self) -> Result<(), Error> {
        check(unsafe { (self.table.wake)(self.raw) })
    }
}

impl Poller<'_> {
    /// Socket beobachten.
    ///
    /// # Safety
    /// Der Socket muss mit `remove` entfernt werden (oder der Poller weg sein), bevor er geschlossen wird.
    pub unsafe fn add_tcp(&mut self, socket: &TcpSocket<'_>, readable: bool, writable: bool, key: usize) -> Result<(), Error> {
        check(unsafe { (self.table.add_tcp)(self.raw, socket.raw, poll_bits(readable, writable), key as *mut _) })
    }
    /// # Safety
    /// Wie `add_tcp`.
    pub unsafe fn add_udp(&mut self, socket: &UdpSocket<'_>, readable: bool, writable: bool, key: usize) -> Result<(), Error> {
        check(unsafe { (self.table.add_udp)(self.raw, socket.raw, poll_bits(readable, writable), key as *mut _) })
    }
    pub fn modify_tcp(&mut self, socket: &TcpSocket<'_>, readable: bool, writable: bool, key: usize) -> Result<(), Error> {
        check(unsafe { (self.table.modify)(self.raw, socket.raw as *const _, poll_bits(readable, writable), key as *mut _) })
    }
    pub fn remove_tcp(&mut self, socket: &TcpSocket<'_>) -> Result<(), Error> {
        check(unsafe { (self.table.remove)(self.raw, socket.raw as *const _) })
    }
    pub fn remove_udp(&mut self, socket: &UdpSocket<'_>) -> Result<(), Error> {
        check(unsafe { (self.table.remove)(self.raw, socket.raw as *const _) })
    }
    /// Wartet bis zu `timeout_ns`; leer = geweckt; `Code::Busy` = Zeit um.
    pub fn wait(&self, capacity: usize, timeout_ns: u64) -> Result<Vec<PollEvent>, Error> {
        let mut ev = vec![sys::nhal_net_poll_event { user: std::ptr::null_mut(), events: 0 }; capacity.max(1)];
        let mut n = 0usize;
        check(unsafe { (self.table.wait)(self.raw, ev.as_mut_ptr(), ev.len(), timeout_ns, &mut n) })?;
        Ok(ev[..n]
            .iter()
            .map(|e| PollEvent {
                key: e.user as usize,
                readable: e.events & sys::NHAL_POLL_READABLE != 0,
                writable: e.events & sys::NHAL_POLL_WRITABLE != 0,
                error: e.events & sys::NHAL_POLL_ERROR != 0,
            })
            .collect())
    }
    pub fn waker(&self) -> PollWaker<'_> {
        PollWaker { table: self.table, raw: self.raw }
    }
}

impl Drop for Poller<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.destroy)(self.raw) };
    }
}

/* ── net.http ───────────────────────────────────────────────────────────── */

pub struct NetHttp;
impl Feature for NetHttp {
    const NAME: &'static str = "net.http";
    const VERSION: u32 = 1;
    type Table = sys::nhal_net_http_v1;
}

/// Anfrage für `Http::start`.
#[derive(Clone, Copy, Debug, Default)]
pub struct HttpRequest<'s> {
    /// `None` = "GET"
    pub method: Option<&'s str>,
    pub url: &'s str,
    /// "Name: Wert"
    pub headers: &'s [&'s str],
    pub body: &'s [u8],
    pub follow_redirects: bool,
    /// PEM mit vertrauenswürdigen Zertifikaten; `None` = die des Systems.
    pub ca_file: Option<&'s str>,
    /// ganze Anfrage; 0 = 30 s
    pub timeout_ns: u64,
}

/// HTTP/1.1-Client (net.http).
#[derive(Clone, Copy)]
pub struct Http<'a> {
    table: &'a sys::nhal_net_http_v1,
}

impl<'a> Http<'a> {
    /// Schickt die Anfrage los und kehrt sofort zurück.
    pub fn start(&self, req: &HttpRequest<'_>) -> Result<HttpResponse<'a>, Error> {
        let url = c_path(req.url)?;
        let method = req.method.map(c_path).transpose()?;
        let ca = req.ca_file.map(c_path).transpose()?;
        let (_h, h_ptrs) = c_list(req.headers)?;
        let desc = sys::nhal_http_desc {
            struct_size: std::mem::size_of::<sys::nhal_http_desc>() as u32,
            method: method.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
            url: url.as_ptr(),
            headers: h_ptrs.as_ptr(),
            body: if req.body.is_empty() { std::ptr::null() } else { req.body.as_ptr().cast() },
            body_size: req.body.len(),
            flags: if req.follow_redirects { sys::NHAL_HTTP_FOLLOW_REDIRECTS } else { 0 },
            ca_file: ca.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
            timeout_ns: req.timeout_ns,
        };
        let mut raw = std::ptr::null_mut();
        check(unsafe { (self.table.start)(&desc, &mut raw) })?;
        Ok(HttpResponse { table: self.table, raw })
    }
    /// Einfaches GET bis zum Ende: Statuscode und Inhalt (blockiert, höchstens `timeout_ns`).
    pub fn get(&self, url: &str, timeout_ns: u64) -> Result<(u32, Vec<u8>), Error> {
        let mut r = self.start(&HttpRequest { url, follow_redirects: true, timeout_ns, ..Default::default() })?;
        let body = r.read_to_end(timeout_ns.max(1))?;
        Ok((r.status()?.unwrap_or(0), body))
    }
}

/// Laufende Anfrage; `Drop` bricht ab bzw. gibt frei.
pub struct HttpResponse<'a> {
    table: &'a sys::nhal_net_http_v1,
    raw: *mut sys::nhal_http_request,
}

impl HttpResponse<'_> {
    /// Statuscode; `None` = Kopf noch nicht da.
    pub fn status(&mut self) -> Result<Option<u32>, Error> {
        let mut c = 0u32;
        match check(unsafe { (self.table.status)(self.raw, &mut c) }) {
            Ok(()) => Ok(Some(c)),
            Err(e) if e.code == Code::Busy => Ok(None),
            Err(e) => Err(e),
        }
    }
    /// Kopfzeile (Groß-/Kleinschreibung egal, mehrfache mit ", "); `Ok(None)` = fehlt.
    pub fn header(&mut self, name: &str) -> Result<Option<String>, Error> {
        let n = c_path(name)?;
        let mut buf = vec![0u8; 256];
        let mut len = 0usize;
        loop {
            let st = unsafe { (self.table.header)(self.raw, n.as_ptr(), buf.as_mut_ptr().cast(), buf.len(), &mut len) };
            if st.code == sys::NHAL_ERR_INVALID_ARGUMENT && len + 1 > buf.len() {
                buf.resize(len + 1, 0);
                continue;
            }
            if st.code == sys::NHAL_ERR_NOT_FOUND {
                return Ok(None);
            }
            check(st)?;
            buf.truncate(len);
            return Ok(Some(String::from_utf8_lossy(&buf).into_owned()));
        }
    }
    /// Alle Kopfzeilen (Namen klein geschrieben).
    pub fn headers(&mut self) -> Result<Vec<(String, String)>, Error> {
        unsafe extern "C" fn collect(user: *mut std::os::raw::c_void, n: *const c_char, v: *const c_char) -> bool {
            let out = unsafe { &mut *(user as *mut Vec<(String, String)>) };
            out.push((text(n), text(v)));
            true
        }
        let mut out: Vec<(String, String)> = Vec::new();
        check(unsafe { (self.table.headers)(self.raw, collect, &mut out as *mut _ as *mut _) })?;
        Ok(out)
    }
    /// Nicht blockierend; 0 = Inhalt vollständig gelesen, `Code::Busy` = gerade nichts.
    pub fn read(&mut self, buffer: &mut [u8]) -> Result<usize, Error> {
        let mut n = 0usize;
        check(unsafe { (self.table.read)(self.raw, buffer.as_mut_ptr().cast(), buffer.len(), &mut n) })?;
        Ok(n)
    }
    /// Wartet auf Kopf und/oder Inhalt; liefert (Kopf da, Inhalt lesbar); `Code::Busy` = Zeit um.
    pub fn wait(&mut self, headers: bool, body: bool, timeout_ns: u64) -> Result<(bool, bool), Error> {
        let ev = (if headers { sys::NHAL_HTTP_HEADERS } else { 0 }) | (if body { sys::NHAL_HTTP_BODY } else { 0 });
        let mut r = 0u32;
        check(unsafe { (self.table.wait)(self.raw, ev, timeout_ns, &mut r) })?;
        Ok((r & sys::NHAL_HTTP_HEADERS != 0, r & sys::NHAL_HTTP_BODY != 0))
    }
    /// Liest den Inhalt bis zum Ende (blockiert dafür, höchstens `timeout_ns`).
    pub fn read_to_end(&mut self, timeout_ns: u64) -> Result<Vec<u8>, Error> {
        let (mut out, mut buf) = (Vec::new(), vec![0u8; 65536]);
        let start = std::time::Instant::now();
        loop {
            match self.read(&mut buf) {
                Ok(0) => return Ok(out),
                Ok(n) => out.extend_from_slice(&buf[..n]),
                Err(e) if e.code == Code::Busy => {
                    let spent = start.elapsed().as_nanos() as u64;
                    if spent >= timeout_ns {
                        return Err(e);
                    }
                    let _ = self.wait(false, true, (timeout_ns - spent).min(100_000_000));
                }
                Err(e) => return Err(e),
            }
        }
    }
}

impl Drop for HttpResponse<'_> {
    fn drop(&mut self) {
        unsafe { (self.table.close)(self.raw) };
    }
}

impl Context {
    /// Sichere Zufallszahlen aus sys.random, falls aktiv.
    pub fn random(&self) -> Option<Random<'_>> {
        self.table::<SysRandom>().map(|t| Random { table: t })
    }
    /// Kalenderzeit aus time.calendar, falls aktiv.
    pub fn calendar(&self) -> Option<Calendar<'_>> {
        self.table::<TimeCalendar>().map(|t| Calendar { table: t })
    }
    /// Bitten ums Beenden aus sys.stop_request, falls aktiv.
    pub fn stop_requests(&self) -> Option<StopRequests<'_>> {
        self.table::<SysStopRequest>().map(|t| StopRequests { table: t })
    }
    /// Bibliotheken laden aus sys.library, falls aktiv.
    pub fn libraries(&self) -> Option<Libraries<'_>> {
        self.table::<SysLibrary>().map(|t| Libraries { table: t })
    }
    /// Warten auf viele Sockets aus net.poll, falls aktiv.
    pub fn polls(&self) -> Option<Polls<'_>> {
        self.table::<NetPoll>().map(|t| Polls { table: t })
    }
    /// HTTP-Client aus net.http, falls aktiv.
    pub fn http(&self) -> Option<Http<'_>> {
        self.table::<NetHttp>().map(|t| Http { table: t })
    }
}
