//! Rohe C-Schnittstelle (nhal_core.h und Feature-Header). Layout wie in C.
#![allow(non_camel_case_types)]

use std::os::raw::{c_char, c_int, c_void};

pub type nhal_feature_id = u32;
pub const NHAL_FEATURE_NONE: nhal_feature_id = 0;

/// Feature-ID wie im Generator: FNV-1a (32 Bit) über den Namen.
pub const fn feature_id(name: &str) -> nhal_feature_id {
    let bytes = name.as_bytes();
    let mut h: u32 = 0x811c_9dc5;
    let mut i = 0;
    while i < bytes.len() {
        h ^= bytes[i] as u32;
        h = h.wrapping_mul(0x0100_0193);
        i += 1;
    }
    h
}

pub type nhal_code = c_int;
pub const NHAL_OK: nhal_code = 0;
pub const NHAL_ERR_INVALID_ARGUMENT: nhal_code = 1;
pub const NHAL_ERR_UNSUPPORTED: nhal_code = 2;
pub const NHAL_ERR_UNAVAILABLE: nhal_code = 3;
pub const NHAL_ERR_OUT_OF_MEMORY: nhal_code = 4;
pub const NHAL_ERR_IO: nhal_code = 5;
pub const NHAL_ERR_NOT_FOUND: nhal_code = 6;
pub const NHAL_ERR_BUSY: nhal_code = 7;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_status {
    pub code: nhal_code,
    pub feature: nhal_feature_id,
    pub reason: *const c_char,
}

#[repr(C)]
pub struct nhal_allocator {
    pub alloc: Option<unsafe extern "C" fn(*mut c_void, usize, usize) -> *mut c_void>,
    pub free: Option<unsafe extern "C" fn(*mut c_void, *mut c_void, usize)>,
    pub user: *mut c_void,
}

pub type nhal_need = c_int;
pub const NHAL_REQUIRED: nhal_need = 0;
pub const NHAL_OPTIONAL: nhal_need = 1;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_request {
    pub feature: nhal_feature_id,
    pub version: u32,
    pub need: nhal_need,
}

#[repr(C)]
pub struct nhal_manifest {
    pub requests: *const nhal_request,
    pub count: usize,
}

#[repr(C)]
pub struct nhal_init_info {
    pub struct_size: u32,
    pub manifest: *const nhal_manifest,
    pub allocator: *const nhal_allocator,
}

#[repr(C)]
pub struct nhal_context {
    _private: [u8; 0],
}

pub type nhal_support = c_int;

#[repr(C)]
pub struct nhal_feature_info {
    pub id: nhal_feature_id,
    pub name: *const c_char,
    pub version: u32,
    pub support: nhal_support,
    pub active: bool,
    pub status: nhal_status,
}

extern "C" {
    pub fn nhal_code_name(code: nhal_code) -> *const c_char;
    pub fn nhal_build_manifest() -> *const nhal_manifest;
    pub fn nhal_init(info: *const nhal_init_info, out: *mut *mut nhal_context) -> nhal_status;
    pub fn nhal_shutdown(ctx: *mut nhal_context);
    pub fn nhal_get(ctx: *const nhal_context, feature: nhal_feature_id, version: u32) -> *const c_void;
    pub fn nhal_query(ctx: *const nhal_context, feature: nhal_feature_id, info: *mut nhal_feature_info) -> bool;
    pub fn nhal_feature_count() -> usize;
    pub fn nhal_feature_at(ctx: *const nhal_context, index: usize, info: *mut nhal_feature_info) -> bool;
    pub fn nhal_platform_name() -> *const c_char;
    pub fn nhal_feature_name(feature: nhal_feature_id) -> *const c_char;
}

/* time.monotonic v1 */
pub type nhal_time_suspend = c_int;

#[repr(C)]
pub struct nhal_time_monotonic_v1 {
    pub struct_size: u32,
    pub suspend: nhal_time_suspend,
    pub now_ns: unsafe extern "C" fn() -> u64,
    pub resolution_ns: unsafe extern "C" fn() -> u64,
}

/* sys.info v1 */
#[repr(C)]
pub struct nhal_sys_info_data {
    pub os_name: [c_char; 32],
    pub os_version: [c_char; 128],
    pub arch: [c_char; 16],
    pub cpu_name: [c_char; 128],
    pub logical_cores: u32,
    pub physical_cores: u32,
    pub memory_bytes: u64,
    pub memory_is_estimate: bool,
    pub page_size: u32,
    pub cache_line: u32,
}

#[repr(C)]
pub struct nhal_sys_info_v1 {
    pub struct_size: u32,
    pub get: unsafe extern "C" fn(*mut nhal_sys_info_data) -> nhal_status,
}

/* sys.process v1 */
#[repr(C)]
pub struct nhal_sys_process_v1 {
    pub struct_size: u32,
    pub resident_bytes: unsafe extern "C" fn(*mut u64) -> nhal_status,
}

/* fs.file v1 */
#[repr(C)]
pub struct nhal_file {
    _private: [u8; 0],
}

pub const NHAL_FILE_READ: u32 = 1 << 0;
pub const NHAL_FILE_WRITE: u32 = 1 << 1;
pub const NHAL_FILE_CREATE: u32 = 1 << 2;
pub const NHAL_FILE_TRUNCATE: u32 = 1 << 3;
pub const NHAL_FILE_APPEND: u32 = 1 << 4;
pub const NHAL_FILE_EXCLUSIVE: u32 = 1 << 5;

pub type nhal_seek_origin = c_int;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct nhal_file_stat {
    pub exists: bool,
    pub is_dir: bool,
    pub size: u64,
}

#[repr(C)]
pub struct nhal_dir_entry {
    pub name: *const c_char,
    pub is_dir: bool,
    pub size: u64,
}

pub type nhal_dir_fn = unsafe extern "C" fn(user: *mut c_void, entry: *const nhal_dir_entry) -> bool;

#[repr(C)]
pub struct nhal_fs_file_v1 {
    pub struct_size: u32,
    pub open: unsafe extern "C" fn(*const c_char, u32, *mut *mut nhal_file) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_file),
    pub read: unsafe extern "C" fn(*mut nhal_file, *mut c_void, usize, *mut usize) -> nhal_status,
    pub write: unsafe extern "C" fn(*mut nhal_file, *const c_void, usize) -> nhal_status,
    pub seek: unsafe extern "C" fn(*mut nhal_file, i64, nhal_seek_origin, *mut u64) -> nhal_status,
    pub size: unsafe extern "C" fn(*mut nhal_file, *mut u64) -> nhal_status,
    pub sync: unsafe extern "C" fn(*mut nhal_file) -> nhal_status,
    pub stat: unsafe extern "C" fn(*const c_char, *mut nhal_file_stat) -> nhal_status,
    pub list_dir: unsafe extern "C" fn(*const c_char, nhal_dir_fn, *mut c_void) -> nhal_status,
    pub make_dir: unsafe extern "C" fn(*const c_char) -> nhal_status,
    pub remove: unsafe extern "C" fn(*const c_char) -> nhal_status,
    /* neu am Ende: nur, wenn struct_size es abdeckt */
    pub rename: unsafe extern "C" fn(*const c_char, *const c_char) -> nhal_status,
    /* nhal_fs_file_has_ext */
    pub sync_dir: unsafe extern "C" fn(*const c_char) -> nhal_status,
    pub get_mode: unsafe extern "C" fn(*const c_char, *mut u32) -> nhal_status,
    pub set_mode: unsafe extern "C" fn(*const c_char, u32) -> nhal_status,
    pub make_link: unsafe extern "C" fn(*const c_char, *const c_char) -> nhal_status,
    pub read_link: unsafe extern "C" fn(*const c_char, *mut c_char, usize, *mut usize) -> nhal_status,
    pub is_link: unsafe extern "C" fn(*const c_char, *mut bool) -> nhal_status,
    pub lock: unsafe extern "C" fn(*mut nhal_file, bool, bool) -> nhal_status,
    pub unlock: unsafe extern "C" fn(*mut nhal_file) -> nhal_status,
}

/* compute.tensor_basic v1 */
pub const NHAL_TENSOR_MAX_RANK: usize = 4;
pub const NHAL_TENSOR_TRANSPOSE_A: u32 = 1 << 0;
pub const NHAL_TENSOR_TRANSPOSE_B: u32 = 1 << 1;

#[repr(C)]
pub struct nhal_tensor {
    pub data: *mut f32,
    pub rank: u32,
    pub shape: [u32; NHAL_TENSOR_MAX_RANK],
}

#[repr(C)]
pub struct nhal_compute_tensor_basic_v1 {
    pub struct_size: u32,
    pub matmul: unsafe extern "C" fn(*const nhal_tensor, *const nhal_tensor, *mut nhal_tensor, u32) -> nhal_status,
    pub add: unsafe extern "C" fn(*const nhal_tensor, *const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub mul: unsafe extern "C" fn(*const nhal_tensor, *const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub scale: unsafe extern "C" fn(*const nhal_tensor, f32, *mut nhal_tensor) -> nhal_status,
    pub relu: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub softmax: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub sum_last: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub element_count: unsafe extern "C" fn(*const nhal_tensor) -> u64,
    /* hinten angehängt; vorhanden, wenn struct_size sie abdeckt */
    pub sub: unsafe extern "C" fn(*const nhal_tensor, *const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub div: unsafe extern "C" fn(*const nhal_tensor, *const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub sigmoid: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub tanh_op: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub gelu: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub layer_norm: unsafe extern "C" fn(*const nhal_tensor, f32, *mut nhal_tensor) -> nhal_status,
    pub max_last: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
    pub transpose: unsafe extern "C" fn(*const nhal_tensor, *mut nhal_tensor) -> nhal_status,
}

/* net.tls v1 */
pub enum nhal_tls_stream {}
pub const NHAL_TLS_READABLE: u32 = 1 << 0;
pub const NHAL_TLS_WRITABLE: u32 = 1 << 1;

#[repr(C)]
pub struct nhal_tls_options {
    pub struct_size: u32,
    pub ca_file: *const c_char,
    pub server_name: *const c_char,
}

#[repr(C)]
pub struct nhal_net_tls_v1 {
    pub struct_size: u32,
    pub connect: unsafe extern "C" fn(*const c_char, u16, *const nhal_tls_options, *mut *mut nhal_tls_stream) -> nhal_status,
    pub state: unsafe extern "C" fn(*mut nhal_tls_stream) -> nhal_status,
    pub send: unsafe extern "C" fn(*mut nhal_tls_stream, *const c_void, usize, *mut usize) -> nhal_status,
    pub recv: unsafe extern "C" fn(*mut nhal_tls_stream, *mut c_void, usize, *mut usize) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_tls_stream, u32, u64, *mut u32) -> nhal_status,
    pub version: unsafe extern "C" fn(*mut nhal_tls_stream) -> u32,
    pub close: unsafe extern "C" fn(*mut nhal_tls_stream),
    /* Server, hinten angehängt */
    pub listen: unsafe extern "C" fn(*const nhal_net_address, u32, *const nhal_tls_server_options, *mut *mut nhal_tls_listener) -> nhal_status,
    pub accept: unsafe extern "C" fn(*mut nhal_tls_listener, *mut *mut nhal_tls_stream, *mut nhal_net_address) -> nhal_status,
    pub listener_wait: unsafe extern "C" fn(*mut nhal_tls_listener, u64) -> nhal_status,
    pub listener_address: unsafe extern "C" fn(*mut nhal_tls_listener, *mut nhal_net_address) -> nhal_status,
    pub listener_close: unsafe extern "C" fn(*mut nhal_tls_listener),
}

pub enum nhal_tls_listener {}

#[repr(C)]
pub struct nhal_tls_server_options {
    pub struct_size: u32,
    pub cert_file: *const c_char,
    pub key_file: *const c_char,
}

/* fs.async_read v2 */
pub type nhal_fs_request = u64;
pub const NHAL_FS_WAIT_FOREVER: u64 = u64::MAX;
pub type nhal_read_done_fn = Option<unsafe extern "C" fn(*mut c_void, nhal_status, usize)>;

#[repr(C)]
pub struct nhal_fs_async_read_v2 {
    pub struct_size: u32,
    pub submit: unsafe extern "C" fn(*const c_char, u64, usize, *mut c_void, nhal_read_done_fn, *mut c_void, *mut nhal_fs_request) -> nhal_status,
    pub poll: unsafe extern "C" fn(usize) -> usize,
    pub drain: unsafe extern "C" fn(),
    pub pending: unsafe extern "C" fn() -> usize,
    pub wait: unsafe extern "C" fn(nhal_fs_request, u64) -> nhal_status,
    pub result: unsafe extern "C" fn(nhal_fs_request, *mut usize) -> nhal_status,
    pub io_threads: unsafe extern "C" fn() -> u32,
    /* hinten angehängt; vorhanden, wenn struct_size es abdeckt */
    pub cancel: unsafe extern "C" fn(nhal_fs_request) -> nhal_status,
}

/* fs.nworld v1 */
pub enum nhal_nworld {}
pub enum nhal_nworld_writer {}

#[repr(C)]
pub struct nhal_nworld_entry {
    pub key: u64,
    pub offset: u64,
    pub size: u64,
    pub crc32c: u32,
    pub name: *const c_char,
}

#[repr(C)]
pub struct nhal_fs_nworld_v1 {
    pub struct_size: u32,
    pub key: unsafe extern "C" fn(*const c_char) -> u64,
    pub crc32c: unsafe extern "C" fn(u32, *const c_void, usize) -> u32,
    pub open: unsafe extern "C" fn(*const nhal_fs_async_read_v2, *const c_char, *mut *mut nhal_nworld) -> nhal_status,
    pub status: unsafe extern "C" fn(*mut nhal_nworld) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_nworld),
    pub count: unsafe extern "C" fn(*const nhal_nworld) -> u32,
    pub entry_at: unsafe extern "C" fn(*const nhal_nworld, u32, *mut nhal_nworld_entry) -> nhal_status,
    pub find: unsafe extern "C" fn(*const nhal_nworld, u64, *mut nhal_nworld_entry) -> nhal_status,
    pub read: unsafe extern "C" fn(*mut nhal_nworld, u64, *mut c_void, usize, *mut nhal_fs_request) -> nhal_status,
    pub result: unsafe extern "C" fn(*mut nhal_nworld, nhal_fs_request, *mut usize) -> nhal_status,
    pub writer_create: unsafe extern "C" fn(*const nhal_fs_file_v1, *const c_char, *mut *mut nhal_nworld_writer) -> nhal_status,
    pub writer_add: unsafe extern "C" fn(*mut nhal_nworld_writer, *const c_char, u64, *const c_void, usize) -> nhal_status,
    pub writer_finish: unsafe extern "C" fn(*mut nhal_nworld_writer) -> nhal_status,
    pub writer_abort: unsafe extern "C" fn(*mut nhal_nworld_writer),
}

/* text.truetype v1 */
pub enum nhal_ttf_font {}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_ttf_metrics {
    pub ascent: f32,
    pub descent: f32,
    pub line_gap: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_ttf_glyph_info {
    pub advance: f32,
    pub left_bearing: f32,
    pub x0: i32,
    pub y0: i32,
    pub x1: i32,
    pub y1: i32,
}

#[repr(C)]
pub struct nhal_ttf_shape_desc {
    pub struct_size: u32,
    pub script: u32,
    pub language: u32,
    pub features: *const u32,
    pub feature_count: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_ttf_axis {
    pub tag: u32,
    pub min: f32,
    pub def: f32,
    pub max: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_ttf_variation {
    pub tag: u32,
    pub value: f32,
}

#[repr(C)]
pub struct nhal_text_truetype_v1 {
    pub struct_size: u32,
    pub load: unsafe extern "C" fn(*const c_void, usize, *mut *mut nhal_ttf_font) -> nhal_status,
    pub destroy: unsafe extern "C" fn(*mut nhal_ttf_font),
    pub scale_for_pixel_height: unsafe extern "C" fn(*const nhal_ttf_font, f32) -> f32,
    pub metrics: unsafe extern "C" fn(*const nhal_ttf_font, f32, *mut nhal_ttf_metrics),
    pub glyph_index: unsafe extern "C" fn(*const nhal_ttf_font, u32) -> u32,
    pub glyph_info: unsafe extern "C" fn(*const nhal_ttf_font, u32, f32, *mut nhal_ttf_glyph_info) -> nhal_status,
    pub kerning: unsafe extern "C" fn(*const nhal_ttf_font, u32, u32, f32) -> f32,
    pub rasterize: unsafe extern "C" fn(*const nhal_ttf_font, u32, f32, *mut u8, u32, u32, u32) -> nhal_status,
    pub bake: unsafe extern "C" fn(*const nhal_ttf_font, *const c_void, *mut c_void) -> nhal_status,
    /* hinten angehängt; vorhanden, wenn struct_size sie abdeckt */
    pub shape: unsafe extern "C" fn(*const nhal_ttf_font, *const u32, u32, *const nhal_ttf_shape_desc, *mut u32, *mut u32, u32, *mut u32) -> nhal_status,
    pub axes: unsafe extern "C" fn(*const nhal_ttf_font, *mut nhal_ttf_axis, u32) -> u32,
    pub set_variation: unsafe extern "C" fn(*mut nhal_ttf_font, *const nhal_ttf_variation, u32) -> nhal_status,
}

/* net (address.h) */
pub const NHAL_NET_IPV4: c_int = 4;
pub const NHAL_NET_IPV6: c_int = 6;
pub const NHAL_NET_ADDRESS_TEXT_MAX: usize = 48;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_net_address {
    pub family: c_int,
    pub bytes: [u8; 16],
    pub port: u16,
}

/* net.resolve v1 */
#[repr(C)]
pub struct nhal_net_resolve_v1 {
    pub struct_size: u32,
    pub resolve: unsafe extern "C" fn(*const c_char, u16, u32, *mut nhal_net_address, u32, *mut u32) -> nhal_status,
}

/* net.socket_tcp v1 */
pub enum nhal_tcp_socket {}
pub const NHAL_TCP_READABLE: u32 = 1 << 0;
pub const NHAL_TCP_WRITABLE: u32 = 1 << 1;

#[repr(C)]
pub struct nhal_net_socket_tcp_v1 {
    pub struct_size: u32,
    pub parse_address: unsafe extern "C" fn(*const c_char, *mut nhal_net_address) -> nhal_status,
    pub format_address: unsafe extern "C" fn(*const nhal_net_address, *mut c_char, usize) -> usize,
    pub listen: unsafe extern "C" fn(*const nhal_net_address, u32, *mut *mut nhal_tcp_socket) -> nhal_status,
    pub accept: unsafe extern "C" fn(*mut nhal_tcp_socket, *mut *mut nhal_tcp_socket, *mut nhal_net_address) -> nhal_status,
    pub connect: unsafe extern "C" fn(*const nhal_net_address, *mut *mut nhal_tcp_socket) -> nhal_status,
    pub connected: unsafe extern "C" fn(*mut nhal_tcp_socket) -> nhal_status,
    pub send: unsafe extern "C" fn(*mut nhal_tcp_socket, *const c_void, usize, *mut usize) -> nhal_status,
    pub recv: unsafe extern "C" fn(*mut nhal_tcp_socket, *mut c_void, usize, *mut usize) -> nhal_status,
    pub shutdown_send: unsafe extern "C" fn(*mut nhal_tcp_socket) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_tcp_socket, u32, u64, *mut u32) -> nhal_status,
    pub local_address: unsafe extern "C" fn(*mut nhal_tcp_socket, *mut nhal_net_address) -> nhal_status,
    pub peer_address: unsafe extern "C" fn(*mut nhal_tcp_socket, *mut nhal_net_address) -> nhal_status,
    pub set_nodelay: unsafe extern "C" fn(*mut nhal_tcp_socket, bool) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_tcp_socket),
}

/* sys.shell v1 */
#[repr(C)]
pub struct nhal_sys_shell_v1 {
    pub struct_size: u32,
    pub program_dir: unsafe extern "C" fn(*mut c_char, usize) -> nhal_status,
    pub resource_dir: unsafe extern "C" fn(*mut c_char, usize) -> nhal_status,
    pub user_data_dir: unsafe extern "C" fn(*const c_char, *mut c_char, usize) -> nhal_status,
    pub open: unsafe extern "C" fn(*const c_char) -> nhal_status,
}

/* net.socket_udp v1 */
pub enum nhal_udp_socket {}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_udp_datagram {
    pub received: bool,
    pub truncated: bool,
    pub size: usize,
    pub from: nhal_net_address,
}

#[repr(C)]
pub struct nhal_net_socket_udp_v1 {
    pub struct_size: u32,
    pub parse_address: unsafe extern "C" fn(*const c_char, *mut nhal_net_address) -> nhal_status,
    pub format_address: unsafe extern "C" fn(*const nhal_net_address, *mut c_char, usize) -> usize,
    pub open: unsafe extern "C" fn(*const nhal_net_address, *mut *mut nhal_udp_socket) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_udp_socket),
    pub local_address: unsafe extern "C" fn(*mut nhal_udp_socket, *mut nhal_net_address) -> nhal_status,
    pub send_to: unsafe extern "C" fn(*mut nhal_udp_socket, *const nhal_net_address, *const c_void, usize) -> nhal_status,
    pub recv_from: unsafe extern "C" fn(*mut nhal_udp_socket, *mut c_void, usize, *mut nhal_udp_datagram) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_udp_socket, u32, *mut bool) -> nhal_status,
}

/* fs.async_write v1 */
pub const NHAL_WRITE_CREATE: u32 = 1 << 0;
pub const NHAL_WRITE_TRUNCATE: u32 = 1 << 1;
pub type nhal_write_done_fn = Option<unsafe extern "C" fn(*mut c_void, nhal_status, usize)>;

#[repr(C)]
pub struct nhal_fs_async_write_v1 {
    pub struct_size: u32,
    pub submit: unsafe extern "C" fn(*const c_char, u64, *const c_void, usize, u32, nhal_write_done_fn, *mut c_void, *mut nhal_fs_request) -> nhal_status,
    pub poll: unsafe extern "C" fn(usize) -> usize,
    pub drain: unsafe extern "C" fn(),
    pub pending: unsafe extern "C" fn() -> usize,
    pub wait: unsafe extern "C" fn(nhal_fs_request, u64) -> nhal_status,
    pub result: unsafe extern "C" fn(nhal_fs_request, *mut usize) -> nhal_status,
    pub io_threads: unsafe extern "C" fn() -> u32,
    /* hinten angehängt; vorhanden, wenn struct_size es abdeckt */
    pub cancel: unsafe extern "C" fn(nhal_fs_request) -> nhal_status,
}

/* audio.decode v1 */
pub enum nhal_audio_stream {}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_audio_file_info {
    pub container: c_int,
    pub sample_rate: u32,
    pub channels: u32,
    pub bits_per_sample: u32,
    pub is_float: bool,
    pub frames: u64,
}

#[repr(C)]
pub struct nhal_audio_decode_v1 {
    pub struct_size: u32,
    pub probe: unsafe extern "C" fn(*const c_void, usize, *mut nhal_audio_file_info) -> nhal_status,
    pub decode: unsafe extern "C" fn(*const c_void, usize, *mut f32, u64, *mut nhal_audio_file_info, *mut u64) -> nhal_status,
    /* hinten angehängt; vorhanden, wenn struct_size sie abdeckt */
    pub stream_open: unsafe extern "C" fn(*const c_void, usize, *mut nhal_audio_file_info, *mut *mut nhal_audio_stream) -> nhal_status,
    pub stream_read: unsafe extern "C" fn(*mut nhal_audio_stream, *mut f32, u64, *mut u64) -> nhal_status,
    pub stream_seek: unsafe extern "C" fn(*mut nhal_audio_stream, u64) -> nhal_status,
    pub stream_tell: unsafe extern "C" fn(*const nhal_audio_stream) -> u64,
    pub stream_close: unsafe extern "C" fn(*mut nhal_audio_stream),
}

/* ipc.local_socket v1 */
pub enum nhal_ipc_socket {}
pub const NHAL_IPC_READABLE: u32 = 1 << 0;
pub const NHAL_IPC_WRITABLE: u32 = 1 << 1;

#[repr(C)]
pub struct nhal_ipc_local_socket_v1 {
    pub struct_size: u32,
    pub listen: unsafe extern "C" fn(*const c_char, *mut *mut nhal_ipc_socket) -> nhal_status,
    pub accept: unsafe extern "C" fn(*mut nhal_ipc_socket, *mut *mut nhal_ipc_socket) -> nhal_status,
    pub connect: unsafe extern "C" fn(*const c_char, *mut *mut nhal_ipc_socket) -> nhal_status,
    pub send: unsafe extern "C" fn(*mut nhal_ipc_socket, *const c_void, usize, *mut usize) -> nhal_status,
    pub recv: unsafe extern "C" fn(*mut nhal_ipc_socket, *mut c_void, usize, *mut usize) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_ipc_socket, u32, u64, *mut u32) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_ipc_socket),
}

/* proc.spawn v1 */
pub enum nhal_proc {}

#[repr(C)]
pub struct nhal_proc_desc {
    pub struct_size: u32,
    pub program: *const c_char,
    pub args: *const *const c_char,
    pub cwd: *const c_char,
    pub env: *const *const c_char,
    pub flags: u32,
    pub stdout_file: *const c_char,
    pub stderr_file: *const c_char,
    pub pty_cols: u16,
    pub pty_rows: u16,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct nhal_proc_exit {
    pub exit_code: i32,
    pub signal: i32,
}

pub const NHAL_PROC_STDOUT: c_int = 0;
pub const NHAL_PROC_STDERR: c_int = 1;
pub const NHAL_PROC_READABLE_STDOUT: u32 = 1 << 0;
pub const NHAL_PROC_READABLE_STDERR: u32 = 1 << 1;
pub const NHAL_PROC_EXITED: u32 = 1 << 2;

#[repr(C)]
pub struct nhal_proc_spawn_v1 {
    pub struct_size: u32,
    pub spawn: unsafe extern "C" fn(*const nhal_proc_desc, *mut *mut nhal_proc) -> nhal_status,
    pub pid: unsafe extern "C" fn(*const nhal_proc) -> u64,
    pub write: unsafe extern "C" fn(*mut nhal_proc, *const c_void, usize, *mut usize) -> nhal_status,
    pub close_stdin: unsafe extern "C" fn(*mut nhal_proc) -> nhal_status,
    pub read: unsafe extern "C" fn(*mut nhal_proc, c_int, *mut c_void, usize, *mut usize) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_proc, u32, u64, *mut u32) -> nhal_status,
    pub status: unsafe extern "C" fn(*mut nhal_proc, *mut nhal_proc_exit) -> nhal_status,
    pub terminate: unsafe extern "C" fn(*mut nhal_proc, bool) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_proc),
    /* nhal_proc_has_pty */
    pub resize: unsafe extern "C" fn(*mut nhal_proc, u16, u16) -> nhal_status,
}

/* net.websocket v1 */
pub enum nhal_ws {}
pub const NHAL_WS_CONNECTING: c_int = 0;
pub const NHAL_WS_OPEN: c_int = 1;
pub const NHAL_WS_CLOSING: c_int = 2;
pub const NHAL_WS_CLOSED: c_int = 3;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct nhal_ws_message {
    pub size: usize,
    pub text: bool,
    pub truncated: bool,
}

#[repr(C)]
pub struct nhal_ws_options {
    pub ca_file: *const c_char,
}

#[repr(C)]
pub struct nhal_net_websocket_v1 {
    pub struct_size: u32,
    pub connect: unsafe extern "C" fn(*const c_char, *mut *mut nhal_ws) -> nhal_status,
    pub state: unsafe extern "C" fn(*mut nhal_ws) -> c_int,
    pub send: unsafe extern "C" fn(*mut nhal_ws, *const c_void, usize, bool) -> nhal_status,
    pub recv: unsafe extern "C" fn(*mut nhal_ws, *mut c_void, usize, *mut nhal_ws_message) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_ws, u32) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_ws, u16, *const c_char) -> nhal_status,
    pub close_code: unsafe extern "C" fn(*mut nhal_ws) -> u16,
    pub destroy: unsafe extern "C" fn(*mut nhal_ws),
    /* hinten angehängt; vorhanden, wenn struct_size es abdeckt */
    pub connect_ex: unsafe extern "C" fn(*const c_char, *const nhal_ws_options, *mut *mut nhal_ws) -> nhal_status,
}

/* sys.crash_report v1 */
pub const NHAL_CRASH_CORE_DUMP_SYSTEM: c_int = 0;
pub const NHAL_CRASH_CORE_DUMP_OFF: c_int = 1;
pub const NHAL_CRASH_CORE_DUMP_ON: c_int = 2;

#[repr(C)]
pub struct nhal_crash_desc {
    pub directory: *const c_char,
    pub app_name: *const c_char,
    pub app_version: *const c_char,
}

#[repr(C)]
pub struct nhal_sys_crash_report_v1 {
    pub struct_size: u32,
    pub install: unsafe extern "C" fn(*const nhal_crash_desc) -> nhal_status,
    pub uninstall: unsafe extern "C" fn(),
    pub write_report: unsafe extern "C" fn(*const c_char, *mut c_char, usize) -> nhal_status,
    pub previous: unsafe extern "C" fn(*mut c_char, usize) -> nhal_status,
    /* hinten angehängt; vorhanden, wenn struct_size sie abdeckt */
    pub set_core_dump: unsafe extern "C" fn(c_int) -> nhal_status,
    pub core_dump_info: unsafe extern "C" fn(*mut bool, *mut c_char, usize) -> nhal_status,
}

/* thread.scheduler v1 */
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct nhal_task {
    pub index: u32,
    pub generation: u32,
}
pub const NHAL_TASK_HIGH: c_int = 0;
pub const NHAL_TASK_NORMAL: c_int = 1;
pub const NHAL_TASK_LOW: c_int = 2;
pub type nhal_task_fn = Option<unsafe extern "C" fn(*mut c_void)>;

#[repr(C)]
pub struct nhal_thread_scheduler_v1 {
    pub struct_size: u32,
    pub submit: unsafe extern "C" fn(nhal_task_fn, *mut c_void, c_int, *const nhal_task, u32, *mut nhal_task) -> nhal_status,
    pub is_done: unsafe extern "C" fn(nhal_task) -> bool,
    pub wait: unsafe extern "C" fn(nhal_task),
    pub wait_all: unsafe extern "C" fn(),
    pub worker_count: unsafe extern "C" fn() -> u32,
    pub capacity: unsafe extern "C" fn() -> u32,
}

/* window.basic v1 (input/events.h) */
pub const NHAL_EVENT_QUIT: c_int = 1;
pub const NHAL_EVENT_WINDOW_CLOSE: c_int = 2;
pub const NHAL_EVENT_WINDOW_RESIZE: c_int = 3;
pub const NHAL_EVENT_WINDOW_FOCUS: c_int = 4;
pub const NHAL_EVENT_WINDOW_BLUR: c_int = 5;
pub const NHAL_EVENT_KEY_DOWN: c_int = 6;
pub const NHAL_EVENT_KEY_UP: c_int = 7;
pub const NHAL_EVENT_TEXT_INPUT: c_int = 8;
pub const NHAL_EVENT_TEXT_EDITING: c_int = 9;
pub const NHAL_EVENT_MOUSE_MOVE: c_int = 10;
pub const NHAL_EVENT_MOUSE_DOWN: c_int = 11;
pub const NHAL_EVENT_MOUSE_UP: c_int = 12;
pub const NHAL_EVENT_MOUSE_WHEEL: c_int = 13;
pub const NHAL_EVENT_MOUSE_ENTER: c_int = 14;
pub const NHAL_EVENT_MOUSE_LEAVE: c_int = 15;
pub const NHAL_EVENT_FILE_DROP: c_int = 16;
pub const NHAL_EVENT_TOUCH: c_int = 17;
pub const NHAL_EVENT_PEN: c_int = 18;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_key_event {
    pub key: c_int,
    pub mods: u32,
    pub repeat: bool,
    pub native: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_text_event {
    pub text: *const c_char,
    pub cursor: i32,
    pub selection_length: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_mouse_event {
    pub x: f32,
    pub y: f32,
    pub dx: f32,
    pub dy: f32,
    pub button: c_int,
    pub buttons: u32,
    pub clicks: u32,
    pub mods: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_wheel_event {
    pub dx: f32,
    pub dy: f32,
    pub precise: bool,
    pub mods: u32,
    pub x: f32,
    pub y: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_resize_event {
    pub width: u32,
    pub height: u32,
    pub pixel_width: u32,
    pub pixel_height: u32,
    pub scale: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_drop_event {
    pub path: *const c_char,
    pub x: f32,
    pub y: f32,
    pub index: u32,
    pub count: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_touch_event {
    pub id: u64,
    pub phase: c_int,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_pen_event {
    pub id: u64,
    pub phase: c_int,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
    pub tilt_x: f32,
    pub tilt_y: f32,
    pub eraser: bool,
    pub contact: bool,
    pub buttons: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub union nhal_input_event_data {
    pub key: nhal_key_event,
    pub text: nhal_text_event,
    pub mouse: nhal_mouse_event,
    pub wheel: nhal_wheel_event,
    pub resize: nhal_resize_event,
    pub drop: nhal_drop_event,
    pub touch: nhal_touch_event,
    pub pen: nhal_pen_event,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_input_event {
    pub type_: c_int,
    pub window: u32,
    pub time: f64,
    pub synthetic: bool,
    pub data: nhal_input_event_data,
}

#[repr(C)]
pub struct nhal_window_desc {
    pub title: *const c_char,
    pub width: u32,
    pub height: u32,
    pub flags: u32,
    pub canvas: *const c_char,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_window_size {
    pub width: u32,
    pub height: u32,
    pub pixel_width: u32,
    pub pixel_height: u32,
    pub scale: f32,
}

#[repr(C)]
pub struct nhal_window_basic_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*const nhal_window_desc, *mut u32) -> nhal_status,
    pub destroy: unsafe extern "C" fn(u32),
    pub show: unsafe extern "C" fn(u32, bool) -> nhal_status,
    pub set_title: unsafe extern "C" fn(u32, *const c_char) -> nhal_status,
    pub set_size: unsafe extern "C" fn(u32, u32, u32) -> nhal_status,
    pub size: unsafe extern "C" fn(u32, *mut nhal_window_size) -> nhal_status,
    pub native: unsafe extern "C" fn(u32, *mut c_void) -> nhal_status, /* bewusst nicht verpackt */
    pub focused: unsafe extern "C" fn(u32) -> bool,
    pub poll_events: unsafe extern "C" fn(),
    pub wait_events: unsafe extern "C" fn(u32) -> bool,
    pub next_event: unsafe extern "C" fn(*mut nhal_input_event) -> bool,
    pub dropped_events: unsafe extern "C" fn() -> u64,
    pub text_input: unsafe extern "C" fn(u32, bool) -> nhal_status,
    pub set_cursor_visible: unsafe extern "C" fn(u32, bool) -> nhal_status,
    pub push_event: unsafe extern "C" fn(*const nhal_input_event) -> nhal_status,
    pub inject_key: unsafe extern "C" fn(u32, c_int, bool, u32) -> nhal_status,
    pub run: unsafe extern "C" fn(Option<unsafe extern "C" fn(*mut c_void) -> bool>, Option<unsafe extern "C" fn(*mut c_void)>, *mut c_void) -> nhal_status,
    /* neu am Ende: nur, wenn struct_size es abdeckt */
    pub set_relative_mouse: unsafe extern "C" fn(u32, bool) -> nhal_status,
    pub set_fullscreen: unsafe extern "C" fn(u32, bool) -> nhal_status,
    pub fullscreen: unsafe extern "C" fn(u32) -> bool,
    pub raise: unsafe extern "C" fn(u32) -> nhal_status,
    pub set_position: unsafe extern "C" fn(u32, i32, i32) -> nhal_status,
    pub set_text_input_rect: unsafe extern "C" fn(u32, i32, i32, u32, u32) -> nhal_status,
    pub set_cursor: unsafe extern "C" fn(u32, c_int) -> nhal_status,
    pub set_clipboard_text: unsafe extern "C" fn(*const c_char) -> nhal_status,
    pub clipboard_text: unsafe extern "C" fn(*mut c_char, usize, *mut usize) -> nhal_status,
    pub set_state: unsafe extern "C" fn(u32, c_int) -> nhal_status,
    pub state: unsafe extern "C" fn(u32) -> c_int,
    pub key_name: unsafe extern "C" fn(c_int, *mut c_char, usize, *mut usize) -> nhal_status,
}

const _: () = assert!(std::mem::size_of::<nhal_input_event>() == 64);

/* input.state, input.gamepad, input.actions v1 */
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_touch_point {
    pub id: u64,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
}

#[repr(C)]
pub struct nhal_input_state_v1 {
    pub struct_size: u32,
    pub begin_frame: unsafe extern "C" fn(),
    pub feed: unsafe extern "C" fn(*const nhal_input_event),
    pub reset: unsafe extern "C" fn(),
    pub filter_window: unsafe extern "C" fn(u32),
    pub key_down: unsafe extern "C" fn(c_int) -> bool,
    pub key_pressed: unsafe extern "C" fn(c_int) -> bool,
    pub key_released: unsafe extern "C" fn(c_int) -> bool,
    pub mods: unsafe extern "C" fn() -> u32,
    pub mouse_down: unsafe extern "C" fn(c_int) -> bool,
    pub mouse_pressed: unsafe extern "C" fn(c_int) -> bool,
    pub mouse_released: unsafe extern "C" fn(c_int) -> bool,
    pub mouse_clicks: unsafe extern "C" fn(c_int) -> u32,
    pub mouse_position: unsafe extern "C" fn(*mut f32, *mut f32),
    pub mouse_delta: unsafe extern "C" fn(*mut f32, *mut f32),
    pub wheel: unsafe extern "C" fn(*mut f32, *mut f32),
    pub mouse_inside: unsafe extern "C" fn() -> bool,
    pub text: unsafe extern "C" fn() -> *const c_char,
    pub touch_count: unsafe extern "C" fn() -> u32,
    pub touch_at: unsafe extern "C" fn(u32, *mut nhal_touch_point) -> bool,
}

pub const NHAL_GAMEPAD_AXIS_COUNT: usize = 6;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_gamepad_state {
    pub connected: bool,
    pub standard_mapping: bool,
    pub buttons: u32,
    pub axes: [f32; NHAL_GAMEPAD_AXIS_COUNT],
    pub name: [c_char; 64],
}

#[repr(C)]
pub struct nhal_input_gamepad_v1 {
    pub struct_size: u32,
    pub poll: unsafe extern "C" fn(),
    pub state: unsafe extern "C" fn(u32, *mut nhal_gamepad_state) -> bool,
    pub connected_count: unsafe extern "C" fn() -> u32,
    pub features: unsafe extern "C" fn(u32) -> u32,
    pub rumble: unsafe extern "C" fn(u32, f32, f32, u32) -> nhal_status,
    pub trigger_resistance: unsafe extern "C" fn(u32, bool, f32, f32) -> nhal_status,
}

pub const NHAL_GAMEPAD_FEATURE_RUMBLE: u32 = 1 << 0;
pub const NHAL_GAMEPAD_FEATURE_TRIGGER_RESISTANCE: u32 = 1 << 1;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_action_binding {
    pub kind: c_int,
    pub code: u32,
    pub scale: f32,
    pub deadzone: f32,
}

#[repr(C)]
pub struct nhal_input_actions_v1 {
    pub struct_size: u32,
    pub define: unsafe extern "C" fn(*const c_char) -> i32,
    pub find: unsafe extern "C" fn(*const c_char) -> i32,
    pub bind: unsafe extern "C" fn(i32, *const nhal_action_binding) -> nhal_status,
    pub unbind_all: unsafe extern "C" fn(i32),
    pub clear: unsafe extern "C" fn(),
    pub load_default: unsafe extern "C" fn() -> nhal_status,
    pub update: unsafe extern "C" fn(*const nhal_input_state_v1, *const nhal_input_gamepad_v1, u32),
    pub value: unsafe extern "C" fn(i32) -> f32,
    pub down: unsafe extern "C" fn(i32) -> bool,
    pub pressed: unsafe extern "C" fn(i32) -> bool,
    pub released: unsafe extern "C" fn(i32) -> bool,
    pub count: unsafe extern "C" fn() -> u32,
    pub name: unsafe extern "C" fn(i32) -> *const c_char,
}

/* audio.output v1 */
pub enum nhal_audio_out_stream {}
pub type nhal_audio_render_fn = Option<unsafe extern "C" fn(*mut c_void, *mut f32, u32, u32)>;

#[repr(C)]
pub struct nhal_audio_config {
    pub sample_rate: u32,
    pub channels: u32,
    pub frames_per_buffer: u32,
    pub render: nhal_audio_render_fn,
    pub user: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_audio_format {
    pub sample_rate: u32,
    pub channels: u32,
    pub frames_per_buffer: u32,
}

#[repr(C)]
pub struct nhal_audio_output_v1 {
    pub struct_size: u32,
    pub open: unsafe extern "C" fn(*const nhal_audio_config, *mut *mut nhal_audio_out_stream, *mut nhal_audio_format) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_audio_out_stream),
    pub start: unsafe extern "C" fn(*mut nhal_audio_out_stream) -> nhal_status,
    pub stop: unsafe extern "C" fn(*mut nhal_audio_out_stream) -> nhal_status,
    pub state: unsafe extern "C" fn(*const nhal_audio_out_stream) -> c_int,
    pub frames_rendered: unsafe extern "C" fn(*const nhal_audio_out_stream) -> u64,
}

/* audio.input v1 */
pub enum nhal_audio_capture {}

#[repr(C)]
pub struct nhal_audio_input_device {
    pub id: [c_char; 256],
    pub name: [c_char; 256],
    pub is_default: bool,
}

#[repr(C)]
pub struct nhal_audio_input_config {
    pub struct_size: u32,
    pub sample_rate: u32,
    pub channels: u32,
    pub buffer_frames: u32,
    pub device_id: *const c_char,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_audio_input_format {
    pub sample_rate: u32,
    pub channels: u32,
    pub buffer_frames: u32,
}

#[repr(C)]
pub struct nhal_audio_input_v1 {
    pub struct_size: u32,
    pub permission: unsafe extern "C" fn() -> c_int,
    pub request_permission: unsafe extern "C" fn() -> nhal_status,
    pub devices: unsafe extern "C" fn(*mut nhal_audio_input_device, u32, *mut u32) -> nhal_status,
    pub open: unsafe extern "C" fn(*const nhal_audio_input_config, *mut *mut nhal_audio_capture, *mut nhal_audio_input_format) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_audio_capture),
    pub start: unsafe extern "C" fn(*mut nhal_audio_capture) -> nhal_status,
    pub stop: unsafe extern "C" fn(*mut nhal_audio_capture) -> nhal_status,
    pub state: unsafe extern "C" fn(*const nhal_audio_capture) -> c_int,
    pub available: unsafe extern "C" fn(*const nhal_audio_capture) -> u32,
    pub read: unsafe extern "C" fn(*mut nhal_audio_capture, *mut f32, u32) -> u32,
    pub dropped: unsafe extern "C" fn(*const nhal_audio_capture) -> u64,
}
const _: () = assert!(std::mem::size_of::<nhal_audio_input_device>() == 513);
const _: () = assert!(std::mem::size_of::<nhal_audio_input_config>() == 24);
const _: () = assert!(std::mem::size_of::<nhal_audio_input_v1>() == 96);

/* audio.mixer v1 */
pub enum nhal_audio_mixer {}

#[repr(C)]
pub struct nhal_audio_sound {
    pub samples: *const f32,
    pub frames: u32,
    pub channels: u32,
    pub sample_rate: u32,
}

#[repr(C)]
pub struct nhal_audio_mixer_desc {
    pub sample_rate: u32,
    pub channels: u32,
    pub max_voices: u32,
    pub buses: u32,
}

#[repr(C)]
pub struct nhal_audio_play_desc {
    pub bus: u32,
    pub volume: f32,
    pub pan: f32,
    pub pitch: f32,
    pub loop_: bool,
}

#[repr(C)]
pub struct nhal_audio_mixer_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*const nhal_audio_mixer_desc, *mut *mut nhal_audio_mixer) -> nhal_status,
    pub destroy: unsafe extern "C" fn(*mut nhal_audio_mixer),
    pub play: unsafe extern "C" fn(*mut nhal_audio_mixer, *const nhal_audio_sound, *const nhal_audio_play_desc, *mut u32) -> nhal_status,
    pub voice_stop: unsafe extern "C" fn(*mut nhal_audio_mixer, u32) -> nhal_status,
    pub voice_set: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, f32, f32, f32) -> nhal_status,
    pub voice_playing: unsafe extern "C" fn(*const nhal_audio_mixer, u32) -> bool,
    pub bus_set_volume: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, f32) -> nhal_status,
    pub bus_set_filter: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, c_int, f32, f32) -> nhal_status,
    pub bus_set_parent: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, u32) -> nhal_status,
    pub render: unsafe extern "C" fn(*mut nhal_audio_mixer, *mut f32, u32),
    pub voices_active: unsafe extern "C" fn(*const nhal_audio_mixer) -> u32,
    /* hinten angehängt; vorhanden, wenn struct_size sie abdeckt */
    pub stream_play: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, u32, *const nhal_audio_play_desc, *mut u32) -> nhal_status,
    pub stream_queue: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, *const f32, u32) -> nhal_status,
    pub stream_played: unsafe extern "C" fn(*const nhal_audio_mixer, u32) -> u32,
    pub bus_set_reverb: unsafe extern "C" fn(*mut nhal_audio_mixer, u32, f32, f32, f32) -> nhal_status,
}

/* gfx.device v2 */
pub enum nhal_gfx_buffer {}
pub enum nhal_gfx_shader {}
pub enum nhal_gfx_pipeline {}
pub enum nhal_gfx_commands {}
pub enum nhal_gfx_pass {}
pub enum nhal_gfx_texture {}
pub enum nhal_gfx_surface {}
pub enum nhal_gfx_sampler {}
pub enum nhal_gfx_group_layout {}
pub enum nhal_gfx_group {}
pub enum nhal_gfx_fence {}
pub enum nhal_gfx_query_set {}
pub enum nhal_gfx_group_pool {}

#[repr(C)]
pub struct nhal_gfx_query_set_desc {
    pub kind: c_int,
    pub count: u32,
}

#[repr(C)]
pub struct nhal_gfx_compute_pass_desc {
    pub ts_set: *mut nhal_gfx_query_set,
    pub ts_begin: u32,
    pub ts_end: u32,
    pub manual_barriers: bool,
}

#[repr(C)]
pub struct nhal_gfx_group_layout_desc {
    pub binding_count: u32,
    pub bindings: *const nhal_gfx_binding_desc,
}

#[repr(C)]
pub struct nhal_gfx_group_entry {
    pub slot: u32,
    pub buffer: *mut nhal_gfx_buffer,
    pub offset: u64,
    pub size: u64,
    pub texture: *mut nhal_gfx_texture,
    pub sampler: *mut nhal_gfx_sampler,
}

#[repr(C)]
pub struct nhal_gfx_group_desc {
    pub layout: *const nhal_gfx_group_layout,
    pub entry_count: u32,
    pub entries: *const nhal_gfx_group_entry,
    pub pool: *mut nhal_gfx_group_pool,
}

#[repr(C)]
pub struct nhal_gfx_view_desc {
    pub format: c_int,
    pub dimension: c_int,
    pub base_mip: u32,
    pub mip_count: u32,
    pub base_layer: u32,
    pub layer_count: u32,
}

#[repr(C)]
pub struct nhal_gfx_surface_desc {
    pub kind: c_int,
    pub handle: *mut c_void,
}

/// handle: *const nhal_gfx_window_ref – NHAL-Fenster, überall gleich.
pub const NHAL_GFX_SURFACE_WINDOW: c_int = 7;

#[repr(C)]
pub struct nhal_gfx_window_ref {
    pub windows: *const nhal_window_basic_v1,
    pub window: u32,
}

#[repr(C)]
pub struct nhal_gfx_surface_config {
    pub struct_size: u32,
    pub width: u32,
    pub height: u32,
    pub vsync: bool,
    pub srgb: bool,
    pub depth_format: c_int,
    pub color_space: c_int,
}

/// Wie nhal_window_native (gleiche Werte wie nhal_gfx_surface_kind).
#[repr(C)]
pub struct nhal_window_native {
    pub kind: c_int,
    pub handle: *mut c_void,
}
pub type nhal_gfx_read_fn = Option<unsafe extern "C" fn(*mut c_void, nhal_status)>;
pub const NHAL_GFX_BUFFER_UNIFORM: u32 = 1 << 2;
pub const NHAL_GFX_BUFFER_STORAGE: u32 = 1 << 3;
pub const NHAL_GFX_BUFFER_COPY_SRC: u32 = 1 << 4;
pub const NHAL_GFX_BUFFER_COPY_DST: u32 = 1 << 5;
pub const NHAL_GFX_STAGE_COMPUTE: u32 = 1 << 2;
pub const NHAL_GFX_MAX_COLOR_TARGETS: usize = 8;
pub const NHAL_GFX_BIND_UNIFORM_BUFFER: c_int = 1;
pub const NHAL_GFX_BIND_STORAGE_BUFFER: c_int = 2;
pub const NHAL_GFX_BIND_READ_STORAGE_BUFFER: c_int = 3;

#[repr(C)]
pub struct nhal_gfx_info {
    pub backend: *const c_char,
    pub device_name: [c_char; 128],
    pub shader_language: c_int,
    pub unified_memory: bool,
    pub persistent_mapping: bool,
    pub blocking_wait: bool,
    pub timestamp_queries: bool,
    pub indirect_first_instance: bool,
    pub timestamp_period: f64,
    pub max_texture_size: u32,
    pub max_buffer_size: u64,
    pub max_color_targets: u32,
    pub max_color_bytes_per_sample: u32,
    pub max_sampled_textures_per_stage: u32,
    pub max_samplers_per_stage: u32,
    pub max_storage_buffers_per_stage: u32,
    pub max_uniform_buffers_per_stage: u32,
}

#[repr(C)]
pub struct nhal_gfx_buffer_desc {
    pub size: u64,
    pub usage: u32,
}

#[repr(C)]
pub struct nhal_gfx_shader_desc {
    pub msl: *const c_char,
    pub wgsl: *const c_char,
    pub hlsl: *const c_char,
    pub spirv: *const c_void,
    pub spirv_size: usize,
    pub glsl: *const c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_gfx_binding_desc {
    pub slot: u32,
    pub kind: c_int,
    pub stages: u32,
    pub storage_format: c_int,
    pub dimension: c_int,
}

#[repr(C)]
pub struct nhal_gfx_compute_pipeline_desc {
    pub shader: *const nhal_gfx_shader,
    pub entry: *const c_char,
    pub binding_count: u32,
    pub bindings: *const nhal_gfx_binding_desc,
    pub groups: [*const c_void; 3],
    pub constants_size: u32,
    pub workgroup_size: [u32; 3],
}

#[repr(C)]
pub struct nhal_gfx_device_v2 {
    pub struct_size: u32,
    pub ready: unsafe extern "C" fn() -> nhal_status,
    pub poll: unsafe extern "C" fn(),
    pub info: unsafe extern "C" fn(*mut nhal_gfx_info),
    pub take_error: unsafe extern "C" fn(*mut c_char, usize) -> bool,
    pub buffer_create: unsafe extern "C" fn(*const nhal_gfx_buffer_desc, *const c_void, *mut *mut nhal_gfx_buffer) -> nhal_status,
    pub buffer_destroy: unsafe extern "C" fn(*mut nhal_gfx_buffer),
    pub buffer_write: unsafe extern "C" fn(*mut nhal_gfx_buffer, u64, *const c_void, u64) -> nhal_status,
    pub buffer_read: unsafe extern "C" fn(*mut nhal_gfx_buffer, u64, u64, *mut c_void, nhal_gfx_read_fn, *mut c_void) -> nhal_status,
    pub buffer_mapped: unsafe extern "C" fn(*mut nhal_gfx_buffer) -> *mut c_void,
    pub texture_create: unsafe extern "C" fn(*const nhal_gfx_texture_desc, *mut *mut nhal_gfx_texture) -> nhal_status,
    pub texture_destroy: unsafe extern "C" fn(*mut nhal_gfx_texture),
    pub texture_write: unsafe extern "C" fn(*mut nhal_gfx_texture, *const c_void, u32) -> nhal_status,
    pub sampler_create: unsafe extern "C" fn(*const nhal_gfx_sampler_desc, *mut *mut nhal_gfx_sampler) -> nhal_status,
    pub sampler_destroy: unsafe extern "C" fn(*mut nhal_gfx_sampler),
    pub shader_create: unsafe extern "C" fn(*const nhal_gfx_shader_desc, *mut *mut nhal_gfx_shader) -> nhal_status,
    pub shader_destroy: unsafe extern "C" fn(*mut nhal_gfx_shader),
    pub group_layout_create: unsafe extern "C" fn(*const nhal_gfx_group_layout_desc, *mut *mut nhal_gfx_group_layout) -> nhal_status,
    pub group_layout_destroy: unsafe extern "C" fn(*mut nhal_gfx_group_layout),
    pub group_create: unsafe extern "C" fn(*const nhal_gfx_group_desc, *mut *mut nhal_gfx_group) -> nhal_status,
    pub group_destroy: unsafe extern "C" fn(*mut nhal_gfx_group),
    pub render_pipeline_create: unsafe extern "C" fn(*const nhal_gfx_render_pipeline_desc, *mut *mut nhal_gfx_pipeline) -> nhal_status,
    pub compute_pipeline_create: unsafe extern "C" fn(*const nhal_gfx_compute_pipeline_desc, *mut *mut nhal_gfx_pipeline) -> nhal_status,
    pub pipeline_destroy: unsafe extern "C" fn(*mut nhal_gfx_pipeline),
    pub query_set_create: unsafe extern "C" fn(*const nhal_gfx_query_set_desc, *mut *mut nhal_gfx_query_set) -> nhal_status,
    pub query_set_destroy: unsafe extern "C" fn(*mut nhal_gfx_query_set),
    pub commands_begin: unsafe extern "C" fn(*mut *mut nhal_gfx_commands) -> nhal_status,
    pub commands_submit: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut u64) -> nhal_status,
    pub completed: unsafe extern "C" fn() -> u64,
    pub wait: unsafe extern "C" fn(u64, u64) -> nhal_status,
    pub commands_copy_buffer: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_buffer, u64, *mut nhal_gfx_buffer, u64, u64),
    pub commands_copy_texture_to_buffer: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_texture, *mut nhal_gfx_buffer, u64, u32),
    pub commands_resolve_queries: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_query_set, u32, u32, *mut nhal_gfx_buffer, u64),
    pub render_pass_begin: unsafe extern "C" fn(*mut nhal_gfx_commands, *const nhal_gfx_render_pass_desc) -> *mut nhal_gfx_pass,
    pub compute_pass_begin: unsafe extern "C" fn(*mut nhal_gfx_commands, *const c_void) -> *mut nhal_gfx_pass,
    pub pass_end: unsafe extern "C" fn(*mut nhal_gfx_pass),
    pub pass_set_pipeline: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_pipeline),
    pub pass_set_buffer: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_buffer, u64, u64),
    pub pass_set_texture: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_texture),
    pub pass_set_sampler: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_sampler),
    pub pass_set_group: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_group),
    pub pass_set_constants: unsafe extern "C" fn(*mut nhal_gfx_pass, *const c_void, u32),
    pub pass_set_vertex_buffer: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_buffer, u64),
    pub pass_set_index_buffer: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_buffer, c_int, u64),
    pub pass_set_viewport: unsafe extern "C" fn(*mut nhal_gfx_pass, f32, f32, f32, f32),
    pub pass_set_scissor: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, u32, u32, u32),
    pub pass_draw: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, u32, u32, u32),
    pub pass_draw_indexed: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, u32, u32, i32, u32),
    pub pass_draw_indirect: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_buffer, u64),
    pub pass_draw_indexed_indirect: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_buffer, u64),
    pub pass_dispatch: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, u32, u32),
    pub pass_dispatch_indirect: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_buffer, u64),
    pub pass_begin_occlusion: unsafe extern "C" fn(*mut nhal_gfx_pass, u32),
    pub pass_end_occlusion: unsafe extern "C" fn(*mut nhal_gfx_pass),
    pub surface_create: unsafe extern "C" fn(*const nhal_gfx_surface_desc, *mut *mut nhal_gfx_surface) -> nhal_status,
    pub surface_destroy: unsafe extern "C" fn(*mut nhal_gfx_surface),
    pub surface_configure: unsafe extern "C" fn(*mut nhal_gfx_surface, u32, u32, bool) -> nhal_status,
    pub surface_format: unsafe extern "C" fn(*const nhal_gfx_surface) -> c_int,
    pub surface_acquire: unsafe extern "C" fn(*mut nhal_gfx_surface, *mut *mut nhal_gfx_texture) -> nhal_status,
    pub surface_present: unsafe extern "C" fn(*mut nhal_gfx_surface) -> nhal_status,
    pub texture_view_create: unsafe extern "C" fn(*mut nhal_gfx_texture, *const nhal_gfx_view_desc, *mut *mut nhal_gfx_texture) -> nhal_status,
    pub texture_write_level: unsafe extern "C" fn(*mut nhal_gfx_texture, u32, u32, *const c_void, u32) -> nhal_status,
    pub pass_set_stencil_reference: unsafe extern "C" fn(*mut nhal_gfx_pass, u32),
    pub pass_barrier: unsafe extern "C" fn(*mut nhal_gfx_pass),
    pub fence_create: unsafe extern "C" fn(*mut *mut nhal_gfx_fence) -> nhal_status,
    pub fence_destroy: unsafe extern "C" fn(*mut nhal_gfx_fence),
    pub commands_signal_fence: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_fence),
    pub fence_status: unsafe extern "C" fn(*const nhal_gfx_fence) -> nhal_status,
    pub fence_wait: unsafe extern "C" fn(*const nhal_gfx_fence, u64) -> nhal_status,
    pub fence_reset: unsafe extern "C" fn(*mut nhal_gfx_fence),
    pub group_pool_create: unsafe extern "C" fn(*const u32, *mut *mut nhal_gfx_group_pool) -> nhal_status,
    pub group_pool_reset: unsafe extern "C" fn(*mut nhal_gfx_group_pool),
    pub group_pool_destroy: unsafe extern "C" fn(*mut nhal_gfx_group_pool),
    pub surface_configure_ex: unsafe extern "C" fn(*mut nhal_gfx_surface, *const nhal_gfx_surface_config) -> nhal_status,
    pub surface_depth: unsafe extern "C" fn(*mut nhal_gfx_surface) -> *mut nhal_gfx_texture,
    pub commands_generate_mipmaps: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_texture),
    pub depth_resolve_support: unsafe extern "C" fn() -> u32,
    pub format_support: unsafe extern "C" fn(c_int) -> u32,
    pub surface_color_spaces: unsafe extern "C" fn(*mut nhal_gfx_surface) -> u32,
    pub surface_headroom: unsafe extern "C" fn(*mut nhal_gfx_surface) -> f32,
    pub surface_potential_headroom: unsafe extern "C" fn(*mut nhal_gfx_surface) -> f32,
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_device_v2>() == 648);
const _: () = assert!(std::mem::size_of::<nhal_gfx_surface_config>() == 24);
const _: () = assert!(std::mem::size_of::<nhal_gfx_info>() == 200);
const _: () = assert!(std::mem::size_of::<nhal_gfx_binding_desc>() == 20);
const _: () = assert!(std::mem::size_of::<nhal_gfx_compute_pipeline_desc>() == 72);
const _: () = assert!(std::mem::size_of::<nhal_gfx_shader_desc>() == 48);

/* compute.tensor_gpu v1 */
pub enum nhal_tensor_gpu_context {}
pub enum nhal_gpu_tensor {}
pub type TgCtx = *mut nhal_tensor_gpu_context;
pub type TgT = *mut nhal_gpu_tensor;
pub type TgC = *const nhal_gpu_tensor;
pub type TgBinary = unsafe extern "C" fn(TgCtx, *mut nhal_gfx_commands, TgC, TgC, TgT) -> nhal_status;
pub type TgUnary = unsafe extern "C" fn(TgCtx, *mut nhal_gfx_commands, TgC, TgT) -> nhal_status;

#[repr(C)]
pub struct nhal_compute_tensor_gpu_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*const nhal_gfx_device_v2, *mut TgCtx) -> nhal_status,
    pub destroy: unsafe extern "C" fn(TgCtx),
    pub tensor_create: unsafe extern "C" fn(TgCtx, u32, *const u32, *const f32, *mut TgT) -> nhal_status,
    pub tensor_destroy: unsafe extern "C" fn(TgT),
    pub element_count: unsafe extern "C" fn(TgC) -> u64,
    pub upload: unsafe extern "C" fn(TgT, *const f32) -> nhal_status,
    pub download: unsafe extern "C" fn(TgT, *mut f32, nhal_gfx_read_fn, *mut c_void) -> nhal_status,
    pub matmul: unsafe extern "C" fn(TgCtx, *mut nhal_gfx_commands, TgC, TgC, TgT, u32) -> nhal_status,
    pub add: TgBinary,
    pub mul: TgBinary,
    pub scale: unsafe extern "C" fn(TgCtx, *mut nhal_gfx_commands, TgC, f32, TgT) -> nhal_status,
    pub relu: TgUnary,
    pub softmax: TgUnary,
    pub sum_last: TgUnary,
    pub sub: TgBinary,
    pub div: TgBinary,
    pub sigmoid: TgUnary,
    pub tanh_op: TgUnary,
    pub gelu: TgUnary,
    pub layer_norm: unsafe extern "C" fn(TgCtx, *mut nhal_gfx_commands, TgC, f32, TgT) -> nhal_status,
    pub max_last: TgUnary,
    pub transpose: TgUnary,
}
const _: () = assert!(std::mem::size_of::<nhal_compute_tensor_gpu_v1>() == 8 + 22 * 8);

pub const NHAL_GFX_TEXTURE_SAMPLED: u32 = 1 << 0;
pub const NHAL_GFX_TEXTURE_RENDER_TARGET: u32 = 1 << 2;
pub const NHAL_GFX_TEXTURE_COPY_SRC: u32 = 1 << 3;
pub const NHAL_GFX_TEXTURE_COPY_DST: u32 = 1 << 4;

#[repr(C)]
pub struct nhal_gfx_texture_desc {
    pub width: u32,
    pub height: u32,
    pub format: c_int,
    pub usage: u32,
    pub sample_count: u32,
    pub mip_levels: u32,
    pub array_layers: u32,
    pub dimension: c_int,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_gfx_color_attachment {
    pub texture: *mut nhal_gfx_texture,
    pub resolve: *mut nhal_gfx_texture,
    pub load: c_int,
    pub store: c_int,
    pub clear_color: [f32; 4],
}

#[repr(C)]
pub struct nhal_gfx_render_pass_desc {
    pub color_count: u32,
    pub colors: [nhal_gfx_color_attachment; NHAL_GFX_MAX_COLOR_TARGETS],
    pub depth: *mut nhal_gfx_texture,
    pub depth_load: c_int,
    pub depth_store: c_int,
    pub clear_depth: f32,
    pub occlusion: *mut nhal_gfx_query_set,
    pub ts_set: *mut nhal_gfx_query_set,
    pub ts_begin: u32,
    pub ts_end: u32,
    pub stencil_load: c_int,
    pub stencil_store: c_int,
    pub clear_stencil: u32,
    pub depth_resolve: *mut nhal_gfx_texture,
    pub depth_resolve_mode: c_int,
    pub stencil_resolve_mode: c_int,
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_render_pass_desc>() == 408);
const _: () = assert!(std::mem::size_of::<nhal_gfx_texture_desc>() == 32);

/* gfx2d.batch v1 */
pub enum nhal_gfx2d_batch {}
pub enum nhal_gfx2d_font {}

#[repr(C)]
pub struct nhal_gfx2d_desc {
    pub color_format: c_int,
    pub sample_count: u32,
    pub filter: c_int,
    pub max_vertices: u32,
    pub max_indices: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_gfx2d_rect {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}

#[repr(C)]
pub struct nhal_gfx2d_sprite {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub uv: nhal_gfx2d_rect,
    pub rotation: f32,
    pub origin_x: f32,
    pub origin_y: f32,
    pub color: u32,
}

#[repr(C)]
pub struct nhal_gfx2d_tilemap {
    pub atlas: *mut nhal_gfx_texture,
    pub atlas_columns: u32,
    pub atlas_rows: u32,
    pub tiles: *const u16,
    pub map_width: u32,
    pub map_height: u32,
    pub x: f32,
    pub y: f32,
    pub tile_width: f32,
    pub tile_height: f32,
    pub color: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct nhal_gfx2d_glyph {
    pub codepoint: u32,
    pub x: u16,
    pub y: u16,
    pub w: u16,
    pub h: u16,
    pub offset_x: i16,
    pub offset_y: i16,
    pub advance: u16,
}

#[repr(C)]
pub struct nhal_gfx2d_font_desc {
    pub atlas: *mut nhal_gfx_texture,
    pub atlas_width: u32,
    pub atlas_height: u32,
    pub glyphs: *const nhal_gfx2d_glyph,
    pub glyph_count: u32,
    pub line_height: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_gfx2d_vertex {
    pub x: f32,
    pub y: f32,
    pub u: f32,
    pub v: f32,
    pub color: u32,
}

#[repr(C)]
pub struct nhal_gfx2d_batch_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*const nhal_gfx_device_v2, *const nhal_gfx2d_desc, *mut *mut nhal_gfx2d_batch) -> nhal_status,
    pub destroy: unsafe extern "C" fn(*mut nhal_gfx2d_batch),
    pub begin: unsafe extern "C" fn(*mut nhal_gfx2d_batch, u32, u32),
    pub end: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *mut nhal_gfx_pass) -> nhal_status,
    pub set_clip: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *const nhal_gfx2d_rect),
    pub rect: unsafe extern "C" fn(*mut nhal_gfx2d_batch, f32, f32, f32, f32, u32),
    pub sprite: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *mut nhal_gfx_texture, *const nhal_gfx2d_sprite),
    pub tilemap: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *const nhal_gfx2d_tilemap),
    pub triangles: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *mut nhal_gfx_texture, *const nhal_gfx2d_vertex, u32, *const u32, u32),
    pub font_builtin: unsafe extern "C" fn(*mut nhal_gfx2d_batch) -> *const nhal_gfx2d_font,
    pub font_create: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *const nhal_gfx2d_font_desc, *mut *mut nhal_gfx2d_font) -> nhal_status,
    pub font_destroy: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *mut nhal_gfx2d_font),
    pub text: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *const nhal_gfx2d_font, f32, f32, f32, u32, *const c_char) -> f32,
    pub measure: unsafe extern "C" fn(*mut nhal_gfx2d_batch, *const nhal_gfx2d_font, f32, *const c_char, *mut f32) -> f32,
}
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_batch_v1>() == 120);
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_sprite>() == 48);
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_tilemap>() == 56);
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_glyph>() == 20);
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_font_desc>() == 32);
const _: () = assert!(std::mem::size_of::<nhal_gfx2d_desc>() == 20);

/* ui.basic v1 */
pub enum nhal_ui {}

#[repr(C)]
pub struct nhal_ui_input {
    pub width: f32,
    pub height: f32,
    pub mouse_x: f32,
    pub mouse_y: f32,
    pub mouse_buttons: u32,
    pub keys: u32,
    pub text: *const c_char,
    pub wheel: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct nhal_ui_style {
    pub scale: u32,
    pub padding: f32,
    pub spacing: f32,
    pub window_bg: u32,
    pub title_bg: u32,
    pub title_active: u32,
    pub border: u32,
    pub text: u32,
    pub text_dim: u32,
    pub frame: u32,
    pub frame_hover: u32,
    pub frame_active: u32,
    pub accent: u32,
}

#[repr(C)]
pub struct nhal_ui_desc {
    pub gfx2d: *const nhal_gfx2d_batch_v1,
    pub batch: *mut nhal_gfx2d_batch,
    pub style: *const nhal_ui_style,
}

pub type Ui = *mut nhal_ui;
pub type UiC = *const nhal_ui;

#[repr(C)]
pub struct nhal_ui_basic_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*const nhal_ui_desc, *mut Ui) -> nhal_status,
    pub destroy: unsafe extern "C" fn(Ui),
    pub default_style: unsafe extern "C" fn(*mut nhal_ui_style),
    pub set_style: unsafe extern "C" fn(Ui, *const nhal_ui_style),
    pub begin_frame: unsafe extern "C" fn(Ui, *const nhal_ui_input),
    pub end_frame: unsafe extern "C" fn(Ui),
    pub want_mouse: unsafe extern "C" fn(UiC) -> bool,
    pub want_keyboard: unsafe extern "C" fn(UiC) -> bool,
    pub window_begin: unsafe extern "C" fn(Ui, *const c_char, *mut nhal_gfx2d_rect, u32),
    pub window_end: unsafe extern "C" fn(Ui),
    pub label: unsafe extern "C" fn(Ui, *const c_char),
    pub button: unsafe extern "C" fn(Ui, *const c_char) -> bool,
    pub checkbox: unsafe extern "C" fn(Ui, *const c_char, *mut bool) -> bool,
    pub radio: unsafe extern "C" fn(Ui, *const c_char, *mut c_int, c_int) -> bool,
    pub slider: unsafe extern "C" fn(Ui, *const c_char, *mut f32, f32, f32) -> bool,
    pub text_input: unsafe extern "C" fn(Ui, *const c_char, *mut c_char, usize) -> bool,
    pub progress: unsafe extern "C" fn(Ui, f32, *const c_char),
    pub separator: unsafe extern "C" fn(Ui),
    pub same_line: unsafe extern "C" fn(Ui),
    pub last_item: unsafe extern "C" fn(UiC) -> nhal_gfx2d_rect,
    pub listbox: unsafe extern "C" fn(Ui, *const c_char, *const *const c_char, c_int, *mut c_int, c_int) -> bool,
    pub tree_node: unsafe extern "C" fn(Ui, *const c_char, u32) -> bool,
    pub tree_pop: unsafe extern "C" fn(Ui),
    pub selectable: unsafe extern "C" fn(Ui, *const c_char, bool) -> bool,
    pub table_begin: unsafe extern "C" fn(Ui, *const c_char, c_int, *const f32),
    pub table_header: unsafe extern "C" fn(Ui, *const *const c_char),
    pub table_next_column: unsafe extern "C" fn(Ui),
    pub table_end: unsafe extern "C" fn(Ui),
    pub set_font: unsafe extern "C" fn(Ui, *const nhal_gfx2d_font, f32),
    pub text_cursor: unsafe extern "C" fn(UiC, *mut nhal_gfx2d_rect) -> bool,
}
const _: () = assert!(std::mem::size_of::<nhal_ui_basic_v1>() == 248);
const _: () = assert!(std::mem::size_of::<nhal_ui_input>() == 40);
const _: () = assert!(std::mem::size_of::<nhal_ui_style>() == 52);

#[repr(C)]
pub struct nhal_gfx_sampler_desc {
    pub filter: c_int,
    pub address: c_int,
    pub mip_filter: c_int,
    pub compare_enable: bool,
    pub compare: c_int,
    pub max_anisotropy: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_gfx_vertex_attribute {
    pub format: c_int,
    pub offset: u32,
    pub location: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_gfx_vertex_buffer_layout {
    pub stride: u32,
    pub per_instance: bool,
    pub attribute_count: u32,
    pub attributes: [nhal_gfx_vertex_attribute; 8],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_gfx_color_target {
    pub format: c_int,
    pub blend: c_int,
    pub write_mask: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct nhal_gfx_stencil_face {
    pub compare: c_int,
    pub fail_op: c_int,
    pub depth_fail_op: c_int,
    pub pass_op: c_int,
}

#[repr(C)]
pub struct nhal_gfx_render_pipeline_desc {
    pub shader: *const nhal_gfx_shader,
    pub vertex_entry: *const c_char,
    pub fragment_entry: *const c_char,
    pub vertex_buffer_count: u32,
    pub vertex_buffers: *const nhal_gfx_vertex_buffer_layout,
    pub binding_count: u32,
    pub bindings: *const nhal_gfx_binding_desc,
    pub groups: [*const c_void; 3],
    pub constants_size: u32,
    pub color_count: u32,
    pub colors: [nhal_gfx_color_target; NHAL_GFX_MAX_COLOR_TARGETS],
    pub depth_format: c_int,
    pub depth_test: bool,
    pub depth_write: bool,
    pub depth_compare: c_int,
    pub topology: c_int,
    pub cull: c_int,
    pub front_face: c_int,
    pub sample_count: u32,
    pub stencil_test: bool,
    pub stencil_front: nhal_gfx_stencil_face,
    pub stencil_back: nhal_gfx_stencil_face,
    pub stencil_read_mask: u32,
    pub stencil_write_mask: u32,
    pub depth_bias: i32,
    pub depth_bias_slope: f32,
    pub depth_bias_clamp: f32,
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_render_pipeline_desc>() == 272);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_render_pipeline_desc, colors) == 88);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_render_pipeline_desc, depth_format) == 184);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_render_pipeline_desc, stencil_test) == 212);
const _: () = assert!(std::mem::size_of::<nhal_gfx_vertex_buffer_layout>() == 108);
const _: () = assert!(std::mem::size_of::<nhal_gfx_sampler_desc>() == 24);
const _: () = assert!(std::mem::size_of::<nhal_gfx_compute_pass_desc>() == 24);

/* gfx.allocator v1 */
pub enum nhal_gfx_heap {}
pub enum nhal_gfx_ring {}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_gfx_range {
    pub buffer: *mut nhal_gfx_buffer,
    pub offset: u64,
    pub size: u64,
    pub id: u32,
}

#[repr(C)]
pub struct nhal_gfx_heap_desc {
    pub block_size: u64,
    pub usage: u32,
    pub max_blocks: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct nhal_gfx_heap_stats {
    pub blocks: u32,
    pub allocations: u32,
    pub pending_frees: u32,
    pub reserved: u64,
    pub used: u64,
    pub largest_free: u64,
}

#[repr(C)]
pub struct nhal_gfx_ring_desc {
    pub size: u64,
    pub usage: u32,
}

#[repr(C)]
pub struct nhal_gfx_allocator_v1 {
    pub struct_size: u32,
    pub heap_create: unsafe extern "C" fn(*const nhal_gfx_device_v2, *const nhal_gfx_heap_desc, *mut *mut nhal_gfx_heap) -> nhal_status,
    pub heap_destroy: unsafe extern "C" fn(*mut nhal_gfx_heap),
    pub heap_alloc: unsafe extern "C" fn(*mut nhal_gfx_heap, u64, u64, *mut nhal_gfx_range) -> nhal_status,
    pub heap_free: unsafe extern "C" fn(*mut nhal_gfx_heap, *const nhal_gfx_range),
    pub heap_free_after: unsafe extern "C" fn(*mut nhal_gfx_heap, *const nhal_gfx_range, u64),
    pub heap_stats: unsafe extern "C" fn(*mut nhal_gfx_heap, *mut nhal_gfx_heap_stats),
    pub ring_create: unsafe extern "C" fn(*const nhal_gfx_device_v2, *const nhal_gfx_ring_desc, *mut *mut nhal_gfx_ring) -> nhal_status,
    pub ring_destroy: unsafe extern "C" fn(*mut nhal_gfx_ring),
    pub ring_alloc: unsafe extern "C" fn(*mut nhal_gfx_ring, u64, u64, *mut nhal_gfx_range) -> nhal_status,
    pub ring_end_frame: unsafe extern "C" fn(*mut nhal_gfx_ring, u64),
    pub ring_used: unsafe extern "C" fn(*mut nhal_gfx_ring) -> u64,
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_range>() == 32);
const _: () = assert!(std::mem::size_of::<nhal_gfx_heap_stats>() == 40);
const _: () = assert!(std::mem::size_of::<nhal_gfx_allocator_v1>() == 96);

/* gfx.mesh_shader v1 */
#[repr(C)]
pub struct nhal_gfx_mesh_pipeline_desc {
    pub shader: *const nhal_gfx_shader,
    pub object_entry: *const c_char,
    pub mesh_entry: *const c_char,
    pub fragment_entry: *const c_char,
    pub binding_count: u32,
    pub bindings: *const nhal_gfx_binding_desc,
    pub groups: [*const c_void; 3],
    pub constants_size: u32,
    pub color_count: u32,
    pub colors: [nhal_gfx_color_target; NHAL_GFX_MAX_COLOR_TARGETS],
    pub depth_format: c_int,
    pub depth_test: bool,
    pub depth_write: bool,
    pub depth_compare: c_int,
    pub cull: c_int,
    pub front_face: c_int,
    pub sample_count: u32,
    pub object_threads: [u32; 3],
    pub mesh_threads: [u32; 3],
    pub payload_bytes: u32,
}

#[repr(C)]
pub struct nhal_gfx_mesh_shader_v1 {
    pub struct_size: u32,
    pub pipeline_create: unsafe extern "C" fn(*const nhal_gfx_mesh_pipeline_desc, *mut *mut nhal_gfx_pipeline) -> nhal_status,
    pub draw: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, u32, u32),
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_mesh_pipeline_desc>() == 232);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_mesh_pipeline_desc, colors) == 80);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_mesh_pipeline_desc, object_threads) == 200);
const _: () = assert!(std::mem::size_of::<nhal_gfx_mesh_shader_v1>() == 24);

#[repr(C)]
pub struct nhal_gfx_buffer_address_v1 {
    pub struct_size: u32,
    pub address: unsafe extern "C" fn(*mut nhal_gfx_buffer) -> u64,
    pub pass_use: unsafe extern "C" fn(*mut nhal_gfx_pass, *mut nhal_gfx_buffer, bool),
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_buffer_address_v1>() == 24);

#[repr(C)]
pub struct nhal_gfx_atomics64_v1 {
    pub struct_size: u32,
}

/* gfx.raytracing v1 */
pub enum nhal_gfx_accel {}

#[repr(C)]
pub struct nhal_gfx_blas_desc {
    pub vertices: *mut nhal_gfx_buffer,
    pub vertex_offset: u64,
    pub vertex_stride: u32,
    pub vertex_count: u32,
    pub indices: *mut nhal_gfx_buffer,
    pub index_offset: u64,
    pub index_format: c_int,
    pub triangle_count: u32,
    pub opaque: bool,
    pub allow_update: bool,
    pub aabbs: *mut nhal_gfx_buffer,
    pub aabb_offset: u64,
    pub aabb_stride: u32,
    pub aabb_count: u32,
}

#[repr(C)]
pub struct nhal_gfx_tlas_desc {
    pub max_instances: u32,
    pub allow_update: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_gfx_instance {
    pub blas: *const nhal_gfx_accel,
    pub transform: [f32; 12],
    pub mask: u32,
}

#[repr(C)]
pub struct nhal_gfx_tlas_build {
    pub struct_size: u32,
    pub instances: *const nhal_gfx_instance,
    pub count: u32,
    pub instance_ids: *const u32,
    pub refit: bool,
}

#[repr(C)]
pub struct nhal_gfx_raytracing_v1 {
    pub struct_size: u32,
    pub blas_create: unsafe extern "C" fn(*const nhal_gfx_blas_desc, *mut *mut nhal_gfx_accel) -> nhal_status,
    pub tlas_create: unsafe extern "C" fn(*const nhal_gfx_tlas_desc, *mut *mut nhal_gfx_accel) -> nhal_status,
    pub accel_destroy: unsafe extern "C" fn(*mut nhal_gfx_accel),
    pub commands_build_blas: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_accel),
    pub commands_build_tlas: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_accel, *const nhal_gfx_instance, u32),
    pub pass_set_tlas: unsafe extern "C" fn(*mut nhal_gfx_pass, u32, *mut nhal_gfx_accel),
    /* Neu (struct_size prüfen) */
    pub commands_refit_blas: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_accel),
    pub commands_build_tlas_ex: unsafe extern "C" fn(*mut nhal_gfx_commands, *mut nhal_gfx_accel, *const nhal_gfx_tlas_build),
}
const _: () = assert!(std::mem::size_of::<nhal_gfx_blas_desc>() == 80);
const _: () = assert!(std::mem::offset_of!(nhal_gfx_blas_desc, aabbs) == 56);
const _: () = assert!(std::mem::size_of::<nhal_gfx_tlas_desc>() == 8);
const _: () = assert!(std::mem::size_of::<nhal_gfx_instance>() == 64);
const _: () = assert!(std::mem::size_of::<nhal_gfx_tlas_build>() == 40);
const _: () = assert!(std::mem::size_of::<nhal_gfx_raytracing_v1>() == 72);

/* sys.random v1 */
#[repr(C)]
pub struct nhal_sys_random_v1 {
    pub struct_size: u32,
    pub fill: unsafe extern "C" fn(*mut c_void, usize) -> nhal_status,
    pub below: unsafe extern "C" fn(u64, *mut u64) -> nhal_status,
}

/* time.calendar v1 */
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct nhal_datetime {
    pub year: i32,
    pub month: u8,
    pub day: u8,
    pub hour: u8,
    pub minute: u8,
    pub second: u8,
    pub weekday: u8,
    pub yearday: u16,
    pub nanosecond: u32,
    pub utc_offset_s: i32,
}

#[repr(C)]
pub struct nhal_time_calendar_v1 {
    pub struct_size: u32,
    pub now: unsafe extern "C" fn(*mut i64) -> nhal_status,
    pub to_utc: unsafe extern "C" fn(i64, *mut nhal_datetime) -> nhal_status,
    pub to_local: unsafe extern "C" fn(i64, *mut nhal_datetime) -> nhal_status,
    pub from_fields: unsafe extern "C" fn(*const nhal_datetime, *mut i64) -> nhal_status,
}

/* sys.stop_request v1 */
pub const NHAL_STOP_TERMINATE: u32 = 1 << 0;
pub const NHAL_STOP_INTERRUPT: u32 = 1 << 1;
pub const NHAL_STOP_HANGUP: u32 = 1 << 2;
pub const NHAL_STOP_CLOSE: u32 = 1 << 3;
pub const NHAL_STOP_LOGOFF: u32 = 1 << 4;
pub const NHAL_STOP_SHUTDOWN: u32 = 1 << 5;

#[repr(C)]
pub struct nhal_sys_stop_request_v1 {
    pub struct_size: u32,
    pub supported: unsafe extern "C" fn() -> u32,
    pub enable: unsafe extern "C" fn(u32) -> nhal_status,
    pub disable: unsafe extern "C" fn(u32) -> nhal_status,
    pub take: unsafe extern "C" fn(*mut u32) -> nhal_status,
    pub wait: unsafe extern "C" fn(u64, *mut u32) -> nhal_status,
}

/* sys.library v1 */
pub enum nhal_library {}

#[repr(C)]
pub struct nhal_sys_library_v1 {
    pub struct_size: u32,
    pub open: unsafe extern "C" fn(*const c_char, *mut *mut nhal_library) -> nhal_status,
    pub symbol: unsafe extern "C" fn(*mut nhal_library, *const c_char, *mut *mut c_void) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_library),
    pub file_name: unsafe extern "C" fn(*const c_char, *mut c_char, usize, *mut usize) -> nhal_status,
}

/* net.poll v1 */
pub enum nhal_net_poller {}
pub const NHAL_POLL_READABLE: u32 = 1 << 0;
pub const NHAL_POLL_WRITABLE: u32 = 1 << 1;
pub const NHAL_POLL_ERROR: u32 = 1 << 2;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct nhal_net_poll_event {
    pub user: *mut c_void,
    pub events: u32,
}

#[repr(C)]
pub struct nhal_net_poll_v1 {
    pub struct_size: u32,
    pub create: unsafe extern "C" fn(*mut *mut nhal_net_poller) -> nhal_status,
    pub destroy: unsafe extern "C" fn(*mut nhal_net_poller),
    pub add_tcp: unsafe extern "C" fn(*mut nhal_net_poller, *mut nhal_tcp_socket, u32, *mut c_void) -> nhal_status,
    pub add_udp: unsafe extern "C" fn(*mut nhal_net_poller, *mut nhal_udp_socket, u32, *mut c_void) -> nhal_status,
    pub modify: unsafe extern "C" fn(*mut nhal_net_poller, *const c_void, u32, *mut c_void) -> nhal_status,
    pub remove: unsafe extern "C" fn(*mut nhal_net_poller, *const c_void) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_net_poller, *mut nhal_net_poll_event, usize, u64, *mut usize) -> nhal_status,
    pub wake: unsafe extern "C" fn(*mut nhal_net_poller) -> nhal_status,
}

/* net.http v1 */
pub enum nhal_http_request {}
pub const NHAL_HTTP_FOLLOW_REDIRECTS: u32 = 1 << 0;
pub const NHAL_HTTP_HEADERS: u32 = 1 << 0;
pub const NHAL_HTTP_BODY: u32 = 1 << 1;

#[repr(C)]
pub struct nhal_http_desc {
    pub struct_size: u32,
    pub method: *const c_char,
    pub url: *const c_char,
    pub headers: *const *const c_char,
    pub body: *const c_void,
    pub body_size: usize,
    pub flags: u32,
    pub ca_file: *const c_char,
    pub timeout_ns: u64,
}

pub type nhal_http_header_fn = unsafe extern "C" fn(*mut c_void, *const c_char, *const c_char) -> bool;

#[repr(C)]
pub struct nhal_net_http_v1 {
    pub struct_size: u32,
    pub start: unsafe extern "C" fn(*const nhal_http_desc, *mut *mut nhal_http_request) -> nhal_status,
    pub status: unsafe extern "C" fn(*mut nhal_http_request, *mut u32) -> nhal_status,
    pub header: unsafe extern "C" fn(*mut nhal_http_request, *const c_char, *mut c_char, usize, *mut usize) -> nhal_status,
    pub headers: unsafe extern "C" fn(*mut nhal_http_request, nhal_http_header_fn, *mut c_void) -> nhal_status,
    pub read: unsafe extern "C" fn(*mut nhal_http_request, *mut c_void, usize, *mut usize) -> nhal_status,
    pub wait: unsafe extern "C" fn(*mut nhal_http_request, u32, u64, *mut u32) -> nhal_status,
    pub close: unsafe extern "C" fn(*mut nhal_http_request),
}
