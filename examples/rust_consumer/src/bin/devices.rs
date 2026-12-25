//! Which devices there are, what is known and granted, and a copy to each of them and back
//! that a Rust callback asks for. The second copy starts when the first one is over.
//!
//!   devices [ADAPTER]...      cuda, vulkan, or the file of another one
#[path = "../aios.rs"]
mod aios;
use aios::*;
use std::ffi::{c_char, c_int, c_void, CStr, CString};
use std::mem::zeroed;
use std::ptr::{null, null_mut};

const WORDS: usize = 65536;
const BYTES: u64 = 4 * WORDS as u64;

struct Step { devices: *mut c_void, queue: Slot, way: c_int, what: Transfer }

extern "C" fn copy(user: *mut c_void, lane: *mut Lane) -> c_int {
    // SAFETY: the step outlives its request, and the lane is this call's.
    let (s, context) = unsafe { (&*(user as *const Step), (*lane).context) };
    let mut spec: OperationSpec = unsafe { zeroed() };
    (spec.queue, spec.context, spec.flags, spec.lane) = (s.queue, context, 1, lane);
    let mut id = Slot::default();
    match unsafe { aios_operation_transfer(s.devices, &spec, s.way, &s.what, 1, &mut id) } {
        OK => TASK_SUBMITTED, // the copy has only begun; its end is that of this request
        BUSY => TASK_DEFER,   // there will be room
        other if other < 0 => other,
        _ => -100,
    }
}

fn text(field: &[c_char]) -> String {
    // SAFETY: the runtime ends every name with a zero.
    unsafe { CStr::from_ptr(field.as_ptr()) }.to_string_lossy().into_owned()
}
fn mib(bytes: u64, known: bool) -> String {
    if known { format!("{} MiB", bytes >> 20) } else { "unknown".into() }
}

/// SAFETY for all calls below: the layouts are asserted in aios.rs, and everything lives until
/// the instance is closed.
unsafe fn there_and_back(parts: &Parts, devices: *mut c_void, device: Slot, info: &DeviceInfo) -> bool {
    let mut status: DeviceStatus = zeroed();
    for _ in 0..100 {
        need("status", aios_device_get_status(devices, device, &mut status));
        if status.live != 0 { break; }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    let Some(near) = (0..info.domains as usize).find(|&i| info.domain[i].host_access == SUPPORT_YES) else { return true };
    let (mut context, mut queue, mut domains) = (NONE, Slot::default(), [Slot::default(); 2]);
    need("context", aios_context_admit(parts.authority, &0, &mut context));
    need("queue", aios_queue_create(devices, &QueueSpec { device, engine: 0, capacity: 4, flags: 0, reserved: 0 }, &mut queue));
    need("domain", aios_device_domain(devices, device, 0, &mut domains[0]));
    need("domain", aios_device_domain(devices, device, near as u32, &mut domains[1]));
    let take = |domain| {
        let mut a = Slot::default();
        let spec = AllocationSpec { domain, bytes: BYTES, alignment: 0, purpose: 1, reserved: 0, owner: context, queue: Slot::default(), device: Slot::default() };
        need("allocation", aios_allocation_create(devices, &spec, &mut a));
        a
    };
    let (there, out, back) = (take(domains[0]), take(domains[1]), take(domains[1]));
    let words = |a| {
        let mut p = null_mut();
        need("host", aios_allocation_host(devices, a, &mut p));
        std::slice::from_raw_parts_mut(p as *mut u32, WORDS)
    };
    let (from, to) = (words(out), words(back));
    for (i, w) in from.iter_mut().enumerate() { *w = (i as u32).wrapping_mul(2654435761); }
    to.fill(0);
    let end = |allocation| TransferEnd { allocation, address: null_mut(), offset: 0 };
    let ways = if near == 0 { [WITHIN; 2] } else { [TO_DEVICE, FROM_DEVICE] };
    let steps = [
        Step { devices, queue, way: ways[0], what: Transfer { from: end(out), to: end(there), bytes: BYTES } },
        Step { devices, queue, way: ways[1], what: Transfer { from: end(there), to: end(back), bytes: BYTES } },
    ];
    let mut requests: [Request; 2] = zeroed();
    for (i, step) in steps.iter().enumerate() {
        let mut spec: Spec = zeroed_spec(copy);
        (spec.context, spec.user, spec.width, spec.flags) = (context, step as *const Step as *mut c_void, 1, DEFERRABLE | EXTERNAL);
        if i == 1 { (spec.after_count, spec.after[0]) = (1, requests[0]); }
        need("submit", aios_async_submit(parts.async_, &spec, &mut requests[i]));
    }
    let mut good = true;
    for request in requests {
        let mut c: Completion = zeroed();
        need("wait", aios_async_wait(parts.async_, request, 30 * SECOND, &mut c));
        good &= c.outcome == 0;
    }
    good = good && from == to;
    need("queue", aios_queue_destroy(devices, queue));
    need("retire", aios_context_retire(parts.authority, context)); // its memory on the device goes with it
    good
}
fn zeroed_spec(run: extern "C" fn(*mut c_void, *mut Lane) -> c_int) -> Spec {
    let none = Request { async_id: 0, serial: 0, slot: 0, reserved: 0 };
    Spec { context: NONE, run, user: null_mut(), width: 1, flags: 0, max_attempts: 0, after_count: 0, after: [none; 4] }
}

fn main() {
    let mut good = true;
    // SAFETY: as above.
    unsafe {
        let (mut profile, mut limits, mut parts): (Profile, DeviceLimits, Parts) = (zeroed(), zeroed(), zeroed());
        let (mut runtime, mut devices) = (null_mut(), null_mut());
        aios_profile_defaults(&mut profile);
        need("open", aios_instance_open(&profile, &mut runtime));
        need("devices", aios_instance_devices(runtime, null(), &mut devices));
        need("parts", aios_instance_get(runtime, &mut parts));
        aios_device_limits_defaults(&mut limits);
        (limits.memory_bytes, limits.unmeasured) = (16 << 20, 1);
        for name in std::env::args().skip(1) {
            let (file, mut why) = (CString::new(name).unwrap(), [0 as c_char; 200]);
            if aios_instance_load_backend(runtime, file.as_ptr(), null(), &limits, null_mut(), why.as_mut_ptr(), why.len()) != OK {
                println!("going on without: {}", text(&why));
            }
        }
        need("capacity", aios_instance_wait(runtime, 30 * SECOND));
        let (mut all, mut count) = ([Slot::default(); 64], 0);
        need("list", aios_devices_list(devices, all.as_mut_ptr(), 64, &mut count));
        for (i, &device) in all[..count as usize].iter().enumerate() {
            let mut info: DeviceInfo = zeroed();
            need("describe", aios_device_describe(devices, device, &mut info));
            println!("{}", text(&info.name));
            for k in 0..info.domains {
                let (mut domain, mut m): (Slot, DomainStatus) = (Slot::default(), zeroed());
                need("domain", aios_device_domain(devices, device, k, &mut domain));
                need("memory", aios_domain_get_status(devices, domain, &mut m));
                println!("  memory {k}: {}, available {}, may hold {}", mib(m.info.total_bytes, m.info.known & 4 != 0),
                         mib(m.available_bytes, m.known & 8 != 0), mib(m.budget_bytes, true));
            }
            if i > 0 {
                let same = there_and_back(&parts, devices, device, &info);
                println!("  256 KiB there and back: {}", if same { "the same" } else { "NOT the same" });
                good &= same;
            }
        }
        need("close", aios_instance_close(runtime, 0));
        println!("{} devices besides the processor", count - 1);
    }
    std::process::exit(i32::from(!good));
}
