//! The least a Rust program needs to use an installed libaios over its C ABI.
mod aios;
use aios::*;
use std::ffi::{c_int, c_void, CStr};
use std::ptr::null_mut;

/// Runs on a lane. It must not unwind into the runtime.
extern "C" fn square(user: *mut c_void, lane: *mut Lane) -> c_int {
    // SAFETY: the runtime passes the pointer given in the request and an exclusive lane.
    let (number, lane) = unsafe { (&mut *(user as *mut i64), &mut *lane) };
    *number = number.wrapping_mul(*number);
    lane.operations = 1;
    0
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
