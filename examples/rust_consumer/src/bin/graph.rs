//! A Rust application with a table of its own that every context reads, a state for each
//! context, and steps that depend on each other. With the name of a service it also asks
//! that one; the service may be written in any language.
//!
//!   graph [SERVICE]
#[path = "../aios.rs"]
mod aios;
use aios::*;
use std::ffi::{c_int, c_void, CStr, CString};
use std::mem::{zeroed, MaybeUninit};
use std::ptr::{null, null_mut};

const LEAVES: usize = 16;
const NODES: usize = LEAVES + 4 + 1; // each group of four leaves has a node, and these have the root

/// What a step reads and writes. Only the step itself writes `value`, and nobody reads it
/// before the step has completed: that is what `after` is for.
struct Node { table: *const u32, words: usize, inputs: Vec<*const Node>, seed: u64, value: u64 }

fn compute(table: &[u32], seed: u64, inputs: impl Iterator<Item = u64>) -> u64 {
    let mut x = seed;
    for word in table {
        x = x.wrapping_mul(6364136223846793005).wrapping_add(u64::from(*word));
    }
    inputs.fold(x, |x, value| x.rotate_left(7) ^ value)
}

extern "C" fn step(user: *mut c_void, lane: *mut Lane) -> c_int {
    // SAFETY: the node is this step's alone until it completes; its inputs have completed.
    let (node, lane) = unsafe { (&mut *(user as *mut Node), &mut *lane) };
    let table = unsafe { std::slice::from_raw_parts(node.table, node.words) };
    node.value = compute(table, node.seed, node.inputs.iter().map(|n| unsafe { (**n).value }));
    lane.operations = 1;
    0
}

/// The text a service answers, or why it does not.
fn ask(service: &str, text: &str) -> Result<String, String> {
    let name = CString::new(service).map_err(|e| e.to_string())?;
    let mut why = [0i8; 200];
    let (mut client, mut id, mut answer) = (null_mut(), 0, Vec::new());
    let config = ClientConfig { service: name.as_ptr(), directory: null(), timeout_ns: 5 * SECOND, piece_bytes: 0, reserved: 0 };
    // SAFETY: plain values and buffers of the declared sizes; data is read before the next call.
    unsafe {
        if aios_client_connect(&config, &mut client, why.as_mut_ptr(), why.len()) != OK {
            return Err(CStr::from_ptr(why.as_ptr()).to_string_lossy().into_owned());
        }
        let mut event: ClientEvent = zeroed();
        let mut status = aios_client_call(client, 1, text.as_ptr(), text.len(), SECOND, &mut id);
        while status == OK {
            status = aios_client_next(client, 30 * SECOND, &mut event);
            if status != OK || event.kind_of_event != PIECE { break; }
            if event.kind == 0 && event.bytes > 0 { answer.extend_from_slice(std::slice::from_raw_parts(event.data, event.bytes)); }
        }
        aios_client_close(client);
        if status != OK || event.outcome != 0 { return Err(format!("status {status}, outcome {}, code {}", event.outcome, event.code)); }
    }
    String::from_utf8(answer).map_err(|e| e.to_string())
}

fn main() {
    let table: Vec<u32> = (0..4096u32).map(|i| i.wrapping_mul(2654435761)).collect();
    let mut nodes: Vec<Node> = Vec::with_capacity(NODES); // never moves: steps point into it
    // SAFETY: the table and the nodes outlive every request; each request is waited for before
    // its node is read here, and the resource is gone before the table is.
    unsafe {
        assert_eq!(aios_abi_version(), ABI, "built for another ABI");
        let mut profile = MaybeUninit::<Profile>::uninit();
        aios_profile_defaults(profile.as_mut_ptr());
        let (mut runtime, mut parts) = (null_mut(), MaybeUninit::<Parts>::uninit());
        need("open", aios_instance_open(profile.as_ptr(), &mut runtime));
        need("wait", aios_instance_wait(runtime, 30 * SECOND));
        need("get", aios_instance_get(runtime, parts.as_mut_ptr()));
        let parts = parts.assume_init();
        // Lent to the runtime, not copied.
        let spec = ResourceSpec { kind: 0, bytes: std::mem::size_of_val(&table[..]), alignment: 0, owner: zeroed(), flags: 0, public_rights: READ };
        let (external, mut shared) = (External { address: table.as_ptr().cast(), release: None, user: null_mut() }, zeroed());
        need("adopt", aios_resource_adopt(parts.resources, &spec, &external, &mut shared, null_mut()));

        let mut contexts: Vec<Context> = vec![zeroed(); 5];
        let mut requests: Vec<Request> = Vec::new();
        for (i, context) in contexts.iter_mut().enumerate() {
            need("admit", aios_context_admit(parts.authority, &0, context));
            let (mut reference, mut data, mut bytes) = (zeroed(), null(), 0);
            need("acquire", aios_resource_acquire(parts.resources, shared, context, READ, &mut reference));
            need("data", aios_reference_data(parts.resources, reference, &mut data, &mut bytes));
            assert!(data == table.as_ptr().cast() && bytes == spec.bytes, "context {i} sees another table");
        }
        for i in 0..NODES {
            // Which steps are needed first is this program's knowledge, not the runtime's.
            let needs: Vec<usize> = match i {
                0..LEAVES => vec![],
                20 => (16..20).collect(),
                _ => (0..4).map(|k| (i - LEAVES) * 4 + k).collect(),
            };
            let inputs = needs.iter().map(|n| nodes.as_ptr().add(*n)).collect();
            nodes.push(Node { table: table.as_ptr(), words: table.len(), inputs, seed: i as u64, value: 0 });
            let mut after: [Request; 4] = zeroed();
            for (slot, n) in needs.iter().enumerate() { after[slot] = requests[*n]; }
            let context = contexts[if i < LEAVES { i / 4 } else { 4 }];
            let work = Spec { context, run: step, user: nodes.as_mut_ptr().add(i).cast(), width: 1, flags: 0, max_attempts: 0, after_count: needs.len() as u32, after };
            let mut request = zeroed();
            need("submit", aios_async_submit(parts.async_, &work, &mut request));
            requests.push(request);
        }
        for request in &requests {
            let mut done = MaybeUninit::<Completion>::uninit();
            need("complete", aios_async_wait(parts.async_, *request, 30 * SECOND, done.as_mut_ptr()));
            assert_eq!(done.assume_init().outcome, 0);
        }
        for context in contexts { need("retire", aios_context_retire(parts.authority, context)); }
        need("retire the table", aios_resource_retire(parts.resources, null(), shared));
        need("close", aios_instance_close(runtime, 0));
    }
    // The same one after the other, without the runtime.
    let mut serial: Vec<u64> = Vec::new();
    for i in 0..NODES {
        let first = if i < LEAVES { 0..0 } else if i < 20 { (i - LEAVES) * 4..(i - LEAVES) * 4 + 4 } else { 16..20 };
        let value = compute(&table, i as u64, serial[first].iter().copied());
        serial.push(value);
    }
    assert!(nodes.iter().map(|n| n.value).eq(serial.iter().copied()), "not the same as one after the other");
    println!("Rust graph: {NODES} steps, the same as one after the other");
    if let Some(service) = std::env::args().nth(1) {
        match ask(&service, "never odd or even") {
            Ok(answer) => println!("{service} answers: {}", answer.trim()),
            Err(why) => { eprintln!("{why}"); std::process::exit(1) }
        }
    }
}
