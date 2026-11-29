//! Rust-Bindings für NHAL.
//!
//! Wie in C: Die App fordert Features mit Version an, `Context::new` startet
//! NHAL, danach holt man jede Funktionstabelle einmal. Fehlt ein Pflicht-
//! Feature, kommt ein [`Error`] mit dem Grund. Es gibt höchstens einen
//! aktiven Kontext pro Prozess (sonst `Code::Busy`).
//!
//! Abgedeckt sind der Kern, `time.monotonic` und `sys.info`; weitere
//! Features folgen demselben Muster ([`Feature`] + sichere Hülle).

pub mod sys;

use std::ffi::CStr;
use std::fmt;
use std::marker::PhantomData;
use std::os::raw::c_char;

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
