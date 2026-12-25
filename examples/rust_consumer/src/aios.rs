//! The part of include/aios that the programs here use, repeated in Rust.
//! tests/test_abi.c pins these layouts; the assertions below pin them on this side.
#![allow(dead_code)] // no program uses all of it
use std::ffi::{c_char, c_int, c_void};

pub const OK: c_int = 0;
pub const ABI: u32 = 1;
pub const SECOND: u64 = 1_000_000_000;

#[repr(C)]
pub struct Profile {
    pub name: [c_char; 33],
    pub lanes: u32,
    pub other: [u64; 16], // set by aios_profile_defaults, not touched here
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Context { pub slot: u32, pub generation: u32, pub registry_id: u64 }
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Request { pub async_id: u64, pub serial: u64, pub slot: u32, pub reserved: u32 }
#[repr(C)]
pub struct Lane {
    pub context: Context,
    pub task: [u64; 3],
    pub ticket_serial: u64,
    pub lane_generation: u64,
    pub lane: u32,
    pub width: u32,
    pub attempt: u32,
    pub operations: u32,
    pub scratch: *mut c_void,
    pub scratch_bytes: usize,
    pub control: *const c_void,
}
#[repr(C)]
pub struct Spec {
    pub context: Context,
    pub run: extern "C" fn(*mut c_void, *mut Lane) -> c_int,
    pub user: *mut c_void,
    pub width: u32,
    pub flags: u32,
    pub max_attempts: u32,
    pub after_count: u32,
    pub after: [Request; 4],
}
#[repr(C)]
pub struct Completion { pub request: Request, pub context: Context, pub user: *mut c_void, pub outcome: u32, pub code: i32 }
#[repr(C)]
pub struct Parts {
    pub platform: *const c_void, pub threads: *const c_void, pub authority: *mut c_void, pub registry: *mut c_void,
    pub ledger: *mut c_void, pub memory: *mut c_void, pub resources: *mut c_void, pub exchange: *mut c_void,
    pub fms: *mut c_void, pub pool: *mut c_void, pub async_: *mut c_void, pub control: *mut c_void, pub diagnostics: *mut c_void,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Resource { pub directory_id: u64, pub slot: u32, pub generation: u32 }
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Reference { pub directory_id: u64, pub serial: u64, pub slot: u32, pub rights: u32 }
#[repr(C)]
pub struct ResourceSpec { pub kind: u64, pub bytes: usize, pub alignment: usize, pub owner: Context, pub flags: u32, pub public_rights: u32 }
#[repr(C)]
pub struct External {
    pub address: *const c_void,
    pub release: Option<extern "C" fn(*mut c_void, *const c_void, usize)>,
    pub user: *mut c_void,
}
#[repr(C)]
pub struct ClientConfig { pub service: *const c_char, pub directory: *const c_char, pub timeout_ns: u64, pub piece_bytes: u32, pub reserved: u32 }
#[repr(C)]
pub struct ClientEvent { pub id: u64, pub kind_of_event: u32, pub kind: u32, pub outcome: u32, pub code: i32, pub data: *const u8, pub bytes: usize }
pub const READ: u32 = 1;
pub const PIECE: u32 = 1;

const _: () = assert!(size_of::<Resource>() == 16 && size_of::<Reference>() == 24 && size_of::<ResourceSpec>() == 48);
const _: () = assert!(size_of::<External>() == 24 && size_of::<ClientConfig>() == 32 && size_of::<ClientEvent>() == 40);
const _: () = assert!(size_of::<Profile>() == 168 && size_of::<Spec>() == 144 && size_of::<Completion>() == 56);
const _: () = assert!(size_of::<Lane>() == 96 && size_of::<Parts>() == 104);

extern "C" {
    pub fn aios_version() -> *const c_char;
    pub fn aios_abi_version() -> u32;
    pub fn aios_profile_defaults(p: *mut Profile);
    pub fn aios_instance_open(p: *const Profile, out: *mut *mut c_void) -> c_int;
    pub fn aios_instance_wait(i: *mut c_void, timeout_ns: u64) -> c_int;
    pub fn aios_instance_get(i: *mut c_void, out: *mut Parts) -> c_int;
    pub fn aios_instance_close(i: *mut c_void, cancel: c_int) -> c_int;
    pub fn aios_context_admit(authority: *mut c_void, private_bytes: *const u64, out: *mut Context) -> c_int;
    pub fn aios_context_retire(authority: *mut c_void, context: Context) -> c_int;
    pub fn aios_async_submit(service: *mut c_void, spec: *const Spec, out: *mut Request) -> c_int;
    pub fn aios_async_wait(service: *mut c_void, request: Request, timeout_ns: u64, out: *mut Completion) -> c_int;
    pub fn aios_resource_adopt(directory: *mut c_void, spec: *const ResourceSpec, external: *const External, out: *mut Resource, first: *mut Reference) -> c_int;
    pub fn aios_resource_acquire(directory: *mut c_void, resource: Resource, holder: *const Context, rights: u32, out: *mut Reference) -> c_int;
    pub fn aios_resource_retire(directory: *mut c_void, caller: *const Context, resource: Resource) -> c_int;
    pub fn aios_reference_data(directory: *mut c_void, reference: Reference, data: *mut *const c_void, bytes: *mut usize) -> c_int;
    pub fn aios_client_connect(config: *const ClientConfig, out: *mut *mut c_void, error: *mut c_char, size: usize) -> c_int;
    pub fn aios_client_call(client: *mut c_void, operation: u32, data: *const u8, bytes: usize, timeout_ns: u64, id: *mut u64) -> c_int;
    pub fn aios_client_next(client: *mut c_void, timeout_ns: u64, out: *mut ClientEvent) -> c_int;
    pub fn aios_client_close(client: *mut c_void) -> c_int;
}

pub fn need(what: &str, status: c_int) {
    if status != OK {
        eprintln!("{what}: status {status}");
        std::process::exit(1);
    }
}

