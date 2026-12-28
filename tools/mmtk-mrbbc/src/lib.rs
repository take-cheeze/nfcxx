//! mmtk_mrbbc: an MMTk binding for the runtimes of the lowered languages: the mrbbc runtime (tests/mrbbc/runtime/mrbrt.c,
//! built with -DMRBBC_GC_MMTK=1) and the Lua one (tests/lua54bc/runtime/lua54rt.c, -DLUA54RT_GC_MMTK=1). The `mrbbc_`
//! prefix of the C interface is historical: any runtime that gives the three functions below and lays its cells out as
//! described can link it.
//!
//! The runtime keeps its object layout and its tracing code. A cell starts with a 16-byte header whose 32-bit word at
//! offset 8 is the size of what follows it; an object's reference is the address just past that header (mrbbc's GCHdr is
//! the header itself; the Lua runtime puts the 16 bytes in front of its own one). MMTk calls back into C to scan an object
//! (`mrbbc_mmtk_scan_object`, the runtime's `traverse`) and the roots (`mrbbc_mmtk_scan_roots`), and C reports each
//! object it finds through `trace_cb`. Objects never move (the C helpers hold raw pointers, so the plan must be a
//! non-moving one: Immix built with `immix_non_moving` by default, or MarkSweep), so roots are reported as pinning
//! roots and no slot type is needed. Immix allocates by bumping a pointer, which the runtime does inline
//! (`mrbbc_mmtk_fast_path`); MarkSweep allocates from free lists, through `mrbbc_mmtk_alloc` every time.
//!
//! Objects own malloc'd buffers (an Array's items, a Hash's keys...). MMTk has no per-object free hook, so the
//! runtime's own sweep runs in the weak-reference phase (`process_weak_refs`), once the transitive closure is
//! complete and before MMTk releases the dead cells: `mrbbc_mmtk_weak` walks the runtime's list of objects, asks
//! `mrbbc_mmtk_is_live` for each, and frees the buffers of the dead ones. It can also trace more objects there (the
//! ephemerons and the finalized objects of Lua's weak tables) and ask to be called again once their closure is
//! complete, which is how lgc.c's atomic phase runs on MMTk.
//!
//! The program runs on one thread, so there is one mutator; it is the thread that triggers every collection (from an
//! allocation, or a user request), and it waits in `block_for_gc` while the GC workers run.

use std::ffi::c_void;
use std::sync::{Condvar, Mutex, OnceLock};

use mmtk::util::alloc::{AllocationError, AllocatorInfo};
use mmtk::util::copy::{CopySemantics, GCWorkerCopyContext};
use mmtk::util::opaque_pointer::{OpaquePointer, VMMutatorThread, VMThread, VMWorkerThread};
use mmtk::util::{Address, ObjectReference};
use mmtk::vm::slot::{SimpleSlot, UnimplementedMemorySlice};
use mmtk::scheduler::GCWorker;
use mmtk::vm::*;
use mmtk::{memory_manager, AllocationSemantics, MMTKBuilder, Mutator, MMTK};

/// The size of the runtime's GCHdr (mrbrt_internal.h): the reference is this far past the object's start.
const HDR: usize = 16;

#[derive(Default)]
pub struct Mrbbc;

impl VMBinding for Mrbbc {
    type VMObjectModel = Mrbbc;
    type VMScanning = Mrbbc;
    type VMCollection = Mrbbc;
    type VMActivePlan = Mrbbc;
    type VMReferenceGlue = Mrbbc;
    type VMSlot = SimpleSlot;
    type VMMemorySlice = UnimplementedMemorySlice;
    /// the runtime's objects are 16-byte aligned (the pool's size classes and malloc's blocks were)
    const MAX_ALIGNMENT: usize = 16;
}

// ---- what C gives (mrbrt.c, under MRBBC_GC_MMTK) ----

type TraceFn = extern "C" fn(ctx: *mut c_void, obj: *mut c_void);

extern "C" {
    /// the fields of one object, each object it refers to given to `visit`
    fn mrbbc_mmtk_scan_object(obj: *mut c_void, visit: TraceFn, ctx: *mut c_void);
    /// every root (the registered frames, the protected values, the globals, the fibers' contexts)
    fn mrbbc_mmtk_scan_roots(visit: TraceFn, ctx: *mut c_void);
    /// the weak-reference phase, after each transitive closure: the objects given to `visit` are traced (their closure
    /// follows), and a nonzero result asks for another call once it is complete. The last call sweeps: it unlinks the
    /// dead objects and frees their buffers (the cells are MMTk's).
    fn mrbbc_mmtk_weak(visit: TraceFn, ctx: *mut c_void) -> i32;
}

// ---- the instance and the one mutator ----

static INSTANCE: OnceLock<Box<MMTK<Mrbbc>>> = OnceLock::new();
static mut MUTATOR: *mut Mutator<Mrbbc> = std::ptr::null_mut();
static mut LOS_THRESHOLD: usize = usize::MAX;
static mut COLLECTION_READY: bool = false;
/// the mutator's thread pointer: the address of a static, so it is never null
static MUTATOR_TAG: u8 = 0;

fn mmtk() -> &'static MMTK<Mrbbc> {
    INSTANCE.get().expect("mmtk_mrbbc: mrbbc_mmtk_init was not called")
}

fn mutator_tls() -> VMMutatorThread {
    VMMutatorThread(VMThread(OpaquePointer::from_address(Address::from_ref(&MUTATOR_TAG))))
}

fn the_mutator() -> &'static mut Mutator<Mrbbc> {
    unsafe { &mut *MUTATOR }
}

/// Sets MMTk up: MarkSweep with a fixed heap (the runtime's own threshold requests the collections; the heap size is the
/// backstop), then every MMTK_<option> of the environment (MMTK_PLAN=Immix, MMTK_THREADS=1,
/// MMTK_GC_TRIGGER=DynamicHeapSize:16m,1g ...). Idempotent.
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_init() {
    if INSTANCE.get().is_some() {
        return;
    }
    let mut builder = MMTKBuilder::new_no_env_vars();
    builder.set_option("plan", "Immix");
    builder.set_option("gc_trigger", "FixedHeapSize:4g");
    for (k, v) in std::env::vars() {
        if let Some(name) = k.strip_prefix("MMTK_") {
            if !builder.set_option(&name.to_lowercase(), &v) {
                eprintln!("mmtk_mrbbc: ignored {}={}", k, v);
            }
        }
    }
    let instance = memory_manager::mmtk_init::<Mrbbc>(&builder);
    let _ = INSTANCE.set(instance);
    unsafe {
        LOS_THRESHOLD = mmtk().get_plan().constraints().max_non_los_default_alloc_bytes;
        MUTATOR = Box::into_raw(memory_manager::bind_mutator(mmtk(), mutator_tls()));
    }
}

/// Allows collections (the first call starts the GC workers): mrbbc_run calls it when the program's entry starts.
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_enable() {
    unsafe {
        if !COLLECTION_READY {
            COLLECTION_READY = true;
            memory_manager::initialize_collection(mmtk(), VMThread(OpaquePointer::from_address(Address::from_ref(&MUTATOR_TAG))));
        } else {
            memory_manager::enable_collection(mmtk());
        }
    }
}

/// No collection until mrbbc_mmtk_enable: mrbbc_run calls it when the entry has returned.
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_disable() {
    unsafe {
        if COLLECTION_READY {
            let _ = memory_manager::disable_collection(mmtk());
        }
    }
}

/// The allocation fast path for the runtime's C: the address of the default allocator's bump pointer (`cursor`, then
/// `limit`: the cell is at `cursor` when `cursor + bytes <= limit`, and the cursor moves past it) when the plan allocates
/// by bumping (Immix), NULL when it does not (MarkSweep's free lists: every allocation calls `mrbbc_mmtk_alloc`); and in
/// `*los` the size past which an allocation is a large object, which only `mrbbc_mmtk_alloc` takes. A bump allocation
/// needs no post-alloc step (Immix's sets nothing without the `vo_bit` feature).
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_fast_path(los: *mut usize) -> *mut usize {
    unsafe { *los = LOS_THRESHOLD };
    let selector = memory_manager::get_allocator_mapping(mmtk(), AllocationSemantics::Default);
    match AllocatorInfo::new::<Mrbbc>(selector) {
        AllocatorInfo::BumpPointer { bump_pointer_offset } => {
            let base = the_mutator() as *mut Mutator<Mrbbc> as *mut u8;
            unsafe { base.add(bump_pointer_offset) as *mut usize }
        }
        _ => std::ptr::null_mut(),
    }
}

/// `bytes` (the header included), 16-byte aligned; the address of the header, or NULL when the heap is exhausted.
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_alloc(bytes: usize) -> *mut c_void {
    let semantics = if bytes > unsafe { LOS_THRESHOLD } { AllocationSemantics::Los } else { AllocationSemantics::Default };
    let start = memory_manager::alloc(the_mutator(), bytes, 16, 0, semantics);
    if start.is_zero() {
        return std::ptr::null_mut();
    }
    let obj = ObjectReference::from_raw_address(start + HDR).unwrap();
    memory_manager::post_alloc(the_mutator(), obj, bytes, semantics);
    start.to_mut_ptr()
}

/// A full collection now (GC.start, the runtime's threshold).
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_collect() {
    unsafe {
        if !COLLECTION_READY {
            return;
        }
    }
    memory_manager::handle_user_collection_request(mmtk(), mutator_tls());
}

/// Whether the object survived the collection running now (for mrbbc_mmtk_weak, in the weak-reference phase).
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_is_live(obj: *mut c_void) -> i32 {
    match ObjectReference::from_raw_address(Address::from_mut_ptr(obj)) {
        Some(o) => o.is_reachable() as i32,
        None => 0,
    }
}

/// Whether a word is the address of an object (its reference, not a place inside it): for a scan of the C stack, whose words
/// may be anything.
#[cfg(feature = "conservative")]
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_is_object(word: usize) -> i32 {
    if word < 4096 || word & 15 != 0 || word >= 1 << 47 {
        return 0;
    }
    memory_manager::is_mmtk_object(unsafe { Address::from_usize(word) }).is_some() as i32
}

/// The table of the valid-object bits: the bit of an object is number `address >> 3 & 7` of the byte at `address >> 6`. The
/// runtime's inline allocation sets it, as `post_alloc` does for the others.
#[cfg(feature = "conservative")]
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_vo_bits() -> *mut u8 {
    mmtk::util::metadata::vo_bit::vo_bit_side_metadata_addr().to_mut_ptr()
}

/// The bytes MMTk's spaces use now (MRBBC_GC_STATS).
#[no_mangle]
pub extern "C" fn mrbbc_mmtk_used_bytes() -> usize {
    match INSTANCE.get() {
        Some(m) => memory_manager::used_bytes(m),
        None => 0,
    }
}

// ---- tracing: C reports objects through these ----

extern "C" fn trace_cb<OT: ObjectTracer>(ctx: *mut c_void, obj: *mut c_void) {
    let tracer = unsafe { &mut *(ctx as *mut OT) };
    if let Some(o) = ObjectReference::from_raw_address(Address::from_mut_ptr(obj)) {
        let to = tracer.trace_object(o);
        debug_assert!(to == o, "mmtk_mrbbc: an object moved, but the runtime needs a non-moving plan");
    }
}

extern "C" fn root_cb(ctx: *mut c_void, obj: *mut c_void) {
    let roots = unsafe { &mut *(ctx as *mut Vec<ObjectReference>) };
    if let Some(o) = ObjectReference::from_raw_address(Address::from_mut_ptr(obj)) {
        roots.push(o);
    }
}

/// One call of the runtime's weak-reference phase, with the tracer of this round.
fn weak_round<OT: ObjectTracer>(tracer: &mut OT) -> bool {
    unsafe { mrbbc_mmtk_weak(trace_cb::<OT>, tracer as *mut OT as *mut c_void) != 0 }
}

// ---- the binding's traits ----

impl ObjectModel<Mrbbc> for Mrbbc {
    // every bit MMTk keeps is on the side: the header's bits are the runtime's
    const GLOBAL_LOG_BIT_SPEC: VMGlobalLogBitSpec = VMGlobalLogBitSpec::side_first();
    // never written: the plan does not move objects
    const LOCAL_FORWARDING_POINTER_SPEC: VMLocalForwardingPointerSpec = VMLocalForwardingPointerSpec::in_header(0);
    const LOCAL_FORWARDING_BITS_SPEC: VMLocalForwardingBitsSpec = VMLocalForwardingBitsSpec::side_first();
    const LOCAL_MARK_BIT_SPEC: VMLocalMarkBitSpec =
        VMLocalMarkBitSpec::side_after(Self::LOCAL_FORWARDING_BITS_SPEC.as_spec());
    const LOCAL_LOS_MARK_NURSERY_SPEC: VMLocalLOSMarkNurserySpec =
        VMLocalLOSMarkNurserySpec::side_after(Self::LOCAL_MARK_BIT_SPEC.as_spec());
    const OBJECT_REF_OFFSET_LOWER_BOUND: isize = HDR as isize;

    fn copy(_from: ObjectReference, _semantics: CopySemantics, _ctx: &mut GCWorkerCopyContext<Mrbbc>) -> ObjectReference {
        unimplemented!("mmtk_mrbbc: objects do not move")
    }
    fn copy_to(_from: ObjectReference, _to: ObjectReference, _region: Address) -> Address {
        unimplemented!("mmtk_mrbbc: objects do not move")
    }
    fn get_current_size(object: ObjectReference) -> usize {
        // GCHdr.size (offset 8) is the payload's size under MRBBC_GC_MMTK (gc_grow does not add to it there)
        let size = unsafe { (object.to_raw_address() - HDR + 8usize).load::<u32>() } as usize;
        HDR + size
    }
    fn get_size_when_copied(object: ObjectReference) -> usize {
        Self::get_current_size(object)
    }
    fn get_align_when_copied(_object: ObjectReference) -> usize {
        16
    }
    fn get_align_offset_when_copied(_object: ObjectReference) -> usize {
        0
    }
    fn get_type_descriptor(_reference: ObjectReference) -> &'static [i8] {
        unreachable!()
    }
    fn get_reference_when_copied_to(_from: ObjectReference, to: Address) -> ObjectReference {
        ObjectReference::from_raw_address(to + HDR).unwrap()
    }
    fn ref_to_object_start(object: ObjectReference) -> Address {
        object.to_raw_address() - HDR
    }
    fn ref_to_header(object: ObjectReference) -> Address {
        object.to_raw_address() - HDR
    }
    fn dump_object(object: ObjectReference) {
        let kind = unsafe { (object.to_raw_address() - 4usize).load::<u8>() };
        eprintln!("object {} kind byte {} size {}", object, kind, Self::get_current_size(object));
    }
}

impl Scanning<Mrbbc> for Mrbbc {
    fn support_slot_enqueuing(_tls: VMWorkerThread, _object: ObjectReference) -> bool {
        false
    }
    fn scan_object<SV: SlotVisitor<SimpleSlot>>(_tls: VMWorkerThread, _object: ObjectReference, _sv: &mut SV) {
        unreachable!("mmtk_mrbbc: objects are scanned with scan_object_and_trace_edges")
    }
    fn scan_object_and_trace_edges<OT: ObjectTracer>(_tls: VMWorkerThread, object: ObjectReference, tracer: &mut OT) {
        unsafe {
            mrbbc_mmtk_scan_object(object.to_raw_address().to_mut_ptr(), trace_cb::<OT>, tracer as *mut OT as *mut c_void);
        }
    }
    fn notify_initial_thread_scan_complete(_partial_scan: bool, _tls: VMWorkerThread) {}
    fn scan_roots_in_mutator_thread(
        _tls: VMWorkerThread,
        _mutator: &'static mut Mutator<Mrbbc>,
        mut factory: impl RootsWorkFactory<SimpleSlot>,
    ) {
        let mut roots: Vec<ObjectReference> = Vec::new();
        unsafe { mrbbc_mmtk_scan_roots(root_cb, &mut roots as *mut Vec<ObjectReference> as *mut c_void) };
        roots.sort_unstable();
        roots.dedup();
        factory.create_process_pinning_roots_work(roots);
    }
    fn scan_vm_specific_roots(_tls: VMWorkerThread, _factory: impl RootsWorkFactory<SimpleSlot>) {
        // all of them are the mutator's (scan_roots_in_mutator_thread): there is one
    }
    fn supports_return_barrier() -> bool {
        false
    }
    fn prepare_for_roots_re_scanning() {}
    fn process_weak_refs(worker: &mut GCWorker<Mrbbc>, tracer_context: impl ObjectTracerContext<Mrbbc>) -> bool {
        tracer_context.with_tracer(worker, |tracer| weak_round(tracer))
    }
}

/// The stop-the-world handshake with the one mutator: it parks in block_for_gc (`blocked`), the workers wait for that
/// in stop_all_mutators, and resume_mutators moves `epoch` on, which lets it go.
struct Handshake {
    blocked: bool,
    epoch: u64,
}
static HANDSHAKE: Mutex<Handshake> = Mutex::new(Handshake { blocked: false, epoch: 0 });
static HANDSHAKE_CV: Condvar = Condvar::new();

impl Collection<Mrbbc> for Mrbbc {
    fn stop_all_mutators<F: FnMut(&'static mut Mutator<Mrbbc>)>(_tls: VMWorkerThread, mut visitor: F) {
        let mut h = HANDSHAKE.lock().unwrap();
        while !h.blocked {
            h = HANDSHAKE_CV.wait(h).unwrap();
        }
        drop(h);
        visitor(the_mutator());
    }
    fn resume_mutators(_tls: VMWorkerThread) {
        let mut h = HANDSHAKE.lock().unwrap();
        h.epoch += 1;
        HANDSHAKE_CV.notify_all();
    }
    fn block_for_gc(_tls: VMMutatorThread) {
        let mut h = HANDSHAKE.lock().unwrap();
        let epoch = h.epoch;
        h.blocked = true;
        HANDSHAKE_CV.notify_all();
        while h.epoch == epoch {
            h = HANDSHAKE_CV.wait(h).unwrap();
        }
        h.blocked = false;
    }
    fn spawn_gc_thread(_tls: VMThread, ctx: GCThreadContext<Mrbbc>) {
        match ctx {
            GCThreadContext::Worker(worker) => {
                std::thread::Builder::new()
                    .name("mmtk-worker".into())
                    .spawn(move || {
                        // a worker's tls must not be null (a debug assertion in mmtk): the address of a per-thread byte
                        thread_local!(static WORKER_TAG: u8 = const { 0 });
                        let tag = WORKER_TAG.with(|t| Address::from_ref(t));
                        worker.run(VMWorkerThread(VMThread(OpaquePointer::from_address(tag))), mmtk())
                    })
                    .expect("mmtk_mrbbc: cannot start a GC worker");
            }
        }
    }
    fn out_of_memory(_tls: VMThread, err_kind: AllocationError) {
        match err_kind {
            // the allocation returns NULL and the runtime raises NoMemoryError
            AllocationError::HeapOutOfMemory => {}
            AllocationError::MmapOutOfMemory => {
                eprintln!("mmtk_mrbbc: out of address space");
                std::process::abort();
            }
        }
    }
}

impl ActivePlan<Mrbbc> for Mrbbc {
    fn is_mutator(tls: VMThread) -> bool {
        tls.0.to_address() == Address::from_ref(&MUTATOR_TAG)
    }
    fn mutator(_tls: VMMutatorThread) -> &'static mut Mutator<Mrbbc> {
        the_mutator()
    }
    fn mutators<'a>() -> Box<dyn Iterator<Item = &'a mut Mutator<Mrbbc>> + 'a> {
        Box::new(std::iter::once(the_mutator()))
    }
    fn number_of_mutators() -> usize {
        1
    }
}

impl ReferenceGlue<Mrbbc> for Mrbbc {
    type FinalizableType = ObjectReference;
    fn clear_referent(_new_reference: ObjectReference) {}
    fn get_referent(_object: ObjectReference) -> Option<ObjectReference> {
        None
    }
    fn set_referent(_reff: ObjectReference, _referent: ObjectReference) {}
    fn enqueue_references(_references: &[ObjectReference], _tls: VMWorkerThread) {}
}
