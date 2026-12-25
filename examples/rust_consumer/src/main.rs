//! The least a Rust program needs to use an installed libaios over its C ABI.
//! The declarations repeat include/aios; tests/test_service.c pins their layout.
use std::ffi::{c_char, c_int, c_void, CStr};
use std::ptr::null_mut;

const OK: c_int = 0;
const ABI: u32 = 1;
const SECOND: u64 = 1_000_000_000;

#[repr(C)]
struct Profile {
    name: [c_char; 33],
    lanes: u32,
    other: [u64; 16], // set by aios_profile_defaults, not touched here
}
#[repr(C)]
#[derive(Clone, Copy)]
struct Context { slot: u32, generation: u32, registry_id: u64 }
#[repr(C)]
#[derive(Clone, Copy)]
struct Request { async_id: u64, serial: u64, slot: u32, reserved: u32 }
#[repr(C)]
struct Lane {
    context: Context,
    task: [u64; 3],
    ticket_serial: u64,
    lane_generation: u64,
    lane: u32,
    width: u32,
    attempt: u32,
    operations: u32,
    scratch: *mut c_void,
    scratch_bytes: usize,
    control: *const c_void,
}
#[repr(C)]
struct Spec {
    context: Context,
    run: extern "C" fn(*mut c_void, *mut Lane) -> c_int,
    user: *mut c_void,
    width: u32,
    flags: u32,
    max_attempts: u32,
    after_count: u32,
    after: [Request; 4],
}
#[repr(C)]
struct Completion { request: Request, context: Context, user: *mut c_void, outcome: u32, code: i32 }
#[repr(C)]
struct Parts {
    platform: *const c_void, threads: *const c_void, authority: *mut c_void, registry: *mut c_void,
    ledger: *mut c_void, memory: *mut c_void, resources: *mut c_void, exchange: *mut c_void,
    fms: *mut c_void, pool: *mut c_void, async_: *mut c_void, control: *mut c_void, diagnostics: *mut c_void,
}
const _: () = assert!(size_of::<Profile>() == 168 && size_of::<Spec>() == 144 && size_of::<Completion>() == 56);
const _: () = assert!(size_of::<Lane>() == 96 && size_of::<Parts>() == 104);

extern "C" {
    fn aios_version() -> *const c_char;
    fn aios_abi_version() -> u32;
    fn aios_profile_defaults(p: *mut Profile);
    fn aios_instance_open(p: *const Profile, out: *mut *mut c_void) -> c_int;
    fn aios_instance_wait(i: *mut c_void, timeout_ns: u64) -> c_int;
    fn aios_instance_get(i: *mut c_void, out: *mut Parts) -> c_int;
    fn aios_instance_close(i: *mut c_void, cancel: c_int) -> c_int;
    fn aios_context_admit(authority: *mut c_void, private_bytes: *const u64, out: *mut Context) -> c_int;
    fn aios_context_retire(authority: *mut c_void, context: Context) -> c_int;
    fn aios_async_submit(service: *mut c_void, spec: *const Spec, out: *mut Request) -> c_int;
    fn aios_async_wait(service: *mut c_void, request: Request, timeout_ns: u64, out: *mut Completion) -> c_int;
}

/// Runs on a lane. It must not unwind into the runtime.
extern "C" fn square(user: *mut c_void, lane: *mut Lane) -> c_int {
    // SAFETY: the runtime passes the pointer given in the request and an exclusive lane.
    let (number, lane) = unsafe { (&mut *(user as *mut i64), &mut *lane) };
    *number = number.wrapping_mul(*number);
    lane.operations = 1;
    0
}

fn need(what: &str, status: c_int) {
    if status != OK {
        eprintln!("{what}: status {status}");
        std::process::exit(1);
    }
}

fn main() {
    let mut number: i64 = 12;
    let mut done = std::mem::MaybeUninit::<Completion>::uninit();
    // SAFETY: every pointer refers to a live value of the declared layout; `number`
    // outlives the request, which is waited for before it is read again.
    unsafe {
        assert_eq!(aios_abi_version(), ABI, "built for another ABI");
        let mut profile = std::mem::MaybeUninit::<Profile>::uninit();
        aios_profile_defaults(profile.as_mut_ptr());
        let mut runtime = null_mut();
        need("open", aios_instance_open(profile.as_ptr(), &mut runtime));
        need("wait", aios_instance_wait(runtime, 30 * SECOND));
        let mut parts = std::mem::MaybeUninit::<Parts>::uninit();
        need("get", aios_instance_get(runtime, parts.as_mut_ptr()));
        let parts = parts.assume_init();
        let (mut context, mut request) = (Context { slot: 0, generation: 0, registry_id: 0 }, Request { async_id: 0, serial: 0, slot: 0, reserved: 0 });
        need("admit", aios_context_admit(parts.authority, &4096, &mut context));
        let spec = Spec { context, run: square, user: &mut number as *mut i64 as *mut c_void, width: 1, flags: 0, max_attempts: 0, after_count: 0, after: [request; 4] };
        need("submit", aios_async_submit(parts.async_, &spec, &mut request));
        need("complete", aios_async_wait(parts.async_, request, 30 * SECOND, done.as_mut_ptr()));
        need("retire", aios_context_retire(parts.authority, context));
        need("close", aios_instance_close(runtime, 0));
        let version = CStr::from_ptr(aios_version()).to_string_lossy();
        println!("Rust consumer: library {version}, 12 squared on a lane is {number}");
        assert!(done.assume_init().outcome == 0 && number == 144);
    }
}
