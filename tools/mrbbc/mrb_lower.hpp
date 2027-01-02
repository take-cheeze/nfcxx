// mruby 4.0 RITE -> Path B mid-level IR text (tools/mrbbc/mrb_lower.cpp; docs/notes/mrbbc-pathb.md).
#ifndef NFCXX_MRBBC_LOWER_HPP
#define NFCXX_MRBBC_LOWER_HPP

#include <stdexcept>
#include <set>
#include <string>
#include <vector>

#include "mrb_rite.hpp"

namespace mrbbc {

// A program the producer does not lower (an opcode, an operand form or a table it does not handle yet). Such a
// program is refused with exit status 3 and no IR is written.
struct Refused : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A typed native (tests/mrbbc/runtime/mruby_compat/gen_typed_natives.rb writes the table): the Ruby owner and method it
// defines, the C symbol of its typed body (nfcx_typed_<symbol>), and its parameter types (int64_t, double, bool).
struct TypedNative {
  std::string owner, method, symbol;
  std::vector<std::string> params;
};

// An untyped native (tests/mrbbc/runtime/cruby_compat/gen_names.rb --table writes the table): the Ruby owner and method it
// defines, the C symbol of its function (nfcx_shim_<symbol> is its direct entry: MV *ret, MV *self and one MV * per argument),
// its arity, its visibility ("public", "private" or "protected") and its parameter types. A row with no type information
// (typed == false: a CRuby rb_define_method, or any row the table gives "-") takes its arguments as they are. A derived row
// (typed == true: an mruby native whose mrb_get_args format gives its types, int64_t, double or bool) takes an argument only
// when the argument's fact is the parameter's type (untyped_direct_prepare). Only a public row of a fixed arity is ever called
// directly; the others, and any name the table does not give, are dispatched.
struct UntypedNative {
  std::string owner, method, symbol;
  int arity = -1;
  std::string visibility = "public";
  bool typed = false;
  std::vector<std::string> params;  // the parameter types of a typed row, one per argument
};

// A native module function with a C entry of its own (the host writes both): `int nfcx_modfn_<symbol>(MV *ret, MV *a1, ...)`,
// which calls it and gives 1, or gives 0 with nothing done when an argument is not of the type it takes. ret may be the
// register of the receiver; a raise is left pending, as a send's.
struct ModuleNative {
  std::string owner, method, symbol;
  int arity = 0;
};

// The value layout of the registers: value_bytes 8 (a 64-bit tagged word, the default), 4 (a 32-bit word) or 16 (a tag
// byte and an int64). The runtime must be built with the same MRBBC_VALUE (tests/mrbbc/runtime/mrbrt.h).
struct LowerOptions {
  int value_bytes = 8;
  // --typed-natives=FILE: the table of typed natives (gen_typed_natives.rb). Read and checked. A send the facts prove calls a
  // row's C entry point directly (typed_direct_prepare), so the program must link nfcx_shim_<symbol> (--shims). A send to an
  // unproven receiver is tested for the row's owner's class first (NATIVE_WRAPPER), when the program defines that class.
  std::vector<TypedNative> typed_natives;
  // --untyped-natives=FILE: the table of untyped natives (gen_names.rb --table). A send the facts prove to a public row's owner
  // (or an unproven receiver, when no typed row and only this one has the name) calls the row's nfcx_shim_<symbol> with the
  // boxed argument registers (untyped_direct_prepare); the program must link that shim. Everything else dispatches.
  std::vector<UntypedNative> untyped_natives;
  // --module-natives=FILE: the table of module functions a send on the constant module calls directly (ModuleNative rows;
  // nfcx_modfn_shims.h declares their entries).
  std::vector<ModuleNative> module_natives;
  // --world-methods=FILE: the method table of the world the boot recorded (tools/world/world_methods.rb writes it from a
  // manifest). Read only to annotate the census: a "not defined by the program" refusal says whether the world defines its
  // name along its owner's chain. Nothing is lowered differently.
  std::string world_methods;
  // Count the heap values a register copy stores (the runtime built with MRBBC_RC_VERIFY, the walking pool, value size 8):
  // each copy calls mrbbc_rc_inc_word on the word it stores, so the reference counts of the frame's values are kept.
  bool rc_counts = false;
  // Count only the stores into heap objects the lowered code makes itself (the inline SETIV): a runtime that frees by count
  // with uncounted frames (MRBBC_RC_DEFERRED) pins the frames instead. --rc-counts implies it.
  bool rc_heap_counts = false;
  // The data model of the target: 8 for LP64 (long and pointers 8 bytes, the default; the QBE route), 4 for ILP32 (long and
  // pointers 4 bytes: 32-bit Arm through scripts/pathb-c-emit.rb). The IR's (layout ...) header says which. A
  // value word of the 8-byte layout and the int64 of the 16-byte one are then long_long, and long keeps the C long of the
  // runtime's prototypes (argument counts, statuses).
  int pointer_bytes = 8;
  std::vector<std::string> i64_exports;
  // Methods a native mrbgem provides (mrb_define_method in the embedding, see tests/mrbbc/runtime/mruby_compat): a send of one
  // of these names is lowered like a program method's, with the native hook as its fallback (mrbbc_native_user_call).
  // "initialize" is one too: a `new` of a class calls its native initialize only when it is listed here.
  std::vector<std::string> native_methods;
  // --native-owners=FILE: every class or module name the natives' C sources mention, so no other class has a native method.
  // RECV_GUARD then binds a name natives define too (`size`) for the classes that are not listed.
  std::vector<std::string> native_owners;
  // --native-names=FILE: every method name the natives' C sources spell, and every instance variable (with its @) they may
  // store. TYPE_FLOW needs it in a program with natives: a method the list has may get any argument, an ivar any value.
  std::set<std::string> native_names;
  bool native_names_given = false;
  // --type-flow-in=SCOPE (repeatable): the modules and classes whose instances and methods no code but this program's uses (no
  // native, no other image, no Marshal.load), with everything nested in them. TYPE_FLOW covers these only; a program with
  // natives has none without it, any other program has it everywhere.
  std::vector<std::string> type_flow_in;
  // --type-flow-apart=SCOPE (repeatable): modules and classes of this program whose code never holds an object of those scopes (it
  // may name their modules), so its calls on a value nothing is known of are none of theirs.
  std::vector<std::string> type_flow_apart;
  // mrbgem layers (mrb_gems.hpp): the gems of the program's mruby build. gems_set: only the gems in gems (and their
  // dependencies); without_gems: gems taken out (and the gems that depend on them). The builtins and classes of a gem that
  // is out are not there for the program: a call of one is NoMethodError, a constant of one NameError. Default: every gem.
  std::vector<std::string> gems;
  bool gems_set = false;
  std::vector<std::string> without_gems;
  // Omit per-site send/ivar inline-cache globals (direct mrbbc_find*/getiv/setiv calls) and the simple new's cells (a new
  // calls initialize) to save static SRAM on MCUs.
  bool no_ic = false;
  // The size of the runtime's MrbbcCallError's two buffers (MRBBC_ERROR_KIND_BYTES + MRBBC_ERROR_MESSAGE_BYTES, mrbrt.h): the
  // record a function with a rescue keeps in its frame.
  int call_error_bytes = 352;
  // The deepest block nesting the lowering takes: the runtime's MRBBC_MAX_DEPTH, which sizes every closure.
  long max_depth = 16;
  // A frame record is five words unless the frame has a heap frame, an open closure list or a rescue (the runtime's MRBBC_GC_SPLIT);
  // needs no_rt_direct.
  bool gc_split = false;
  // Store nil into registers that are dead, on a few edges of each function's control flow, so the collector does not keep
  // their objects (live roots, mrb_lower.cpp's live_clears). --no-live-roots leaves them as they are.
  bool live_roots = true;
  // FRAME_DEAD: say that a function's frame is its own between two calls ((own "frame")) and where its registers die
  // ((dead R 8), from the liveness of the live roots), so that tools/pathb-cg makes a store to a register only where
  // something may read it. --no-frame-dead leaves both out.
  bool frame_dead = true;
  // SLOW_RARE: the runtime's call of an operator that has an inline way in front of it starts a block that is rarely run
  // ((unlikely)), which tools/pathb-cg puts behind the function's others and makes the stores of FRAME_DEAD in.
  // --no-slow-rare leaves the statement out.
  bool slow_rare = true;
  // ACCESSOR_CELL: with --thread-state, the inlined sites of one accessor share a cache cell. --no-accessor-cell gives
  // each site its own.
  bool accessor_cell = true;
  // --no-jump-thread: a conditional jump to a test of the same register keeps its target (JUMP_THREAD, mrb_lower.cpp's
  // thread_jumps). --no-cmp-direct: a comparison before a conditional jump copies its operands first (CMP_DIRECT, cmp_direct).
  bool jump_thread = true;
  bool cmp_direct = true;
  // --no-kw-rebuild-elide: a body with named keywords and no `**` keeps the Hash of them that the bytecode rebuilds into the
  // keyword register after KEYEND, though nothing reads it (KW_REBUILD, mrb_lower.cpp's elide_kw_rebuild).
  bool kw_rebuild_elide = true;
  // Run a small innermost loop of integer arithmetic in a second copy when its operands are small integers at its entry (mrb_lower.cpp's
  // ver_loops). --no-ver-loops keeps one copy.
  bool ver_loops = true;
  // VEC_LOOPS: a counted loop over Arrays of Integers runs most of its iterations in code without tests, which the code
  // generator's vectorizer takes (mrb_lower_vec.hpp). --no-vec-loops leaves the loop alone.
  bool vec_loops = true;
  // Run a run of arithmetic in a copy when the registers it reads hold what a guard before it tests (mrb_lower.cpp's
  // ver_regions). --no-ver-regions keeps one copy.
  bool ver_regions = true;
  // Give a small innermost loop that indexes Arrays an unboxed body (mrb_lower_plans.hpp's ver_kernel_plan). --no-ver-kernel
  // leaves such a loop as it is.
  bool ver_kernel = true;
  // Let an unboxed loop body test once, before the loop, what its counter's range proves (mrb_lower_plans.hpp's vk_hoist_plan).
  // --no-ver-hoist
  bool ver_hoist = true;
  // Route multi-target sends through mrbbc_user_call_kw instead of inlining a dispatch tree at every call site.
  bool shared_dispatch = false;
  // Direct static sends (on by default; --no-direct-static-sends turns it off): a self call of a name the program defines
  // once, in its class or an ancestor, binds to that method with no lookup (direct_static_target's proof in mrb_lower.cpp), and
  // so does an explicit receiver the type facts prove an instance of its class (recv_direct_prepare). The count of such sends
  // goes to stderr.
  bool direct_static_sends = true;
  // RECV_GUARD (on by default with direct_static_sends; --no-recv-guards turns it off, which a flash-bound target may want):
  // a send to a receiver the facts do not know tests for the classes of the program that define the name and calls their
  // method, else takes the lookup.
  bool recv_guards = true;
  // RECV_GUARD only in the bodies of these methods (Owner#name, or Owner.name for a singleton method) and their blocks; a
  // trailing /bK is ignored, so a hot list works as it is. Empty: everywhere. (--recv-guards-in=FILE)
  std::set<std::string> recv_guards_in;
  // The inline path of an operator on small integers only in the bodies of these methods (named as in recv_guards_in) and their
  // blocks; elsewhere the runtime does it, except where both operands are proved small. Empty: everywhere. (--int-inline-in=FILE)
  std::set<std::string> int_inline_in;
  // Call facts: after x.m1 returns, x is an instance of m1's one class, so a later x.m2 keeps the arms of that class's chain
  // (call_facts_prepare, call_facts_send_prepare; codegen_call_facts.rb). On by default; --no-call-facts disables it.
  bool call_facts = true;
  // TYPE_FLOW (mrb_lower_type_flow.hpp): the kinds of parameters, instance variables and results over the whole program. On by
  // default; --no-type-flow disables it.
  bool type_flow = true;
  bool array_elems = true;  // ARRAY_ELEMS: what the Arrays of each literal hold (--no-array-elems turns it off)
  bool row_dispatch = true;  // ROW_DISPATCH: splat sends of predicted table rows are guarded direct calls (--no-row-dispatch)
  bool struct_flow = true;  // STRUCT_FLOW: the members of Struct classes have kinds (--no-struct-flow turns it off)
  // FAST_ENTRY (on by default; --no-fast-entry turns it off): a small method starts with a copy of its body on the argument
  // words, with no frame, and takes the method's own code from its start when a test fails (fast_entry_ir).
  bool fast_entry = true;
  // A computed send of a name the program does not use statically (send, __send__ or public_send) is not a rebinding site for the
  // facts: the runtime (mrbbc_find_dyn) refuses such a name before its lookup. --no-static-dynamic-sends disables it.
  bool static_dynamic_sends = true;
  // COMPUTED_SEND_GUARD (on by default; --no-send-guard turns it off): a computed send does not turn the type flow off. The
  // methods it may select take anything (flow_send_names), and the runtime refuses the names the facts rely on never
  // being sent (mrbbc_send_guard_init). Needs static_dynamic_sends.
  bool send_guard = true;
  // Static mixins (on by default; --no-static-mixins turns it off): the program's computed sends (`x.send(name, arg)`)
  // never include, extend or prepend -- the runtime raises NotImplementedError if one does -- so they do not turn off
  // direct binding of static sends or ancestor constant resolution.
  bool static_mixins = true;
  // The id dispatchers (mrbbc_user_call, _call_kw, _yield) as one flat chain of tests instead of a halving tree: a C compiler
  // makes the chain a jump table, a few bytes per id, where the tree costs a compare and a branch per id.
  bool flat_dispatch = false;
  // --no-flt-inline: a Float operand of + - * / and the comparisons goes to the runtime (mrbbc_binop) instead of a fast path
  // inlined at each operator site, which a flash-bound target cannot afford.
  bool no_flt_inline = false;
  // FLONUM off (--no-flonum): the runtime is built with -DMRBBC_FLONUM=0 (every Float an object, a Symbol's word
  // (index << 2) | 2). Only the 8-byte layout has flonums (mrbrt.h).
  bool no_flonum = false;
  bool no_enter_inline = false;    // ENTER_INLINE off: every method entry calls mrbbc_method_enter_bind
  // ISA_INLINE off (--no-isa-inline): x.is_a?(Array), kind_of?(String) and the like always call mrbbc_reflect. On, with a
  // closed program and a word layout, a test against Array, String or Hash named by the core constant is decided inline
  // for the common receivers (an Array, String or Hash, or a small Integer); any other receiver calls the runtime.
  bool no_isa_inline = false;
  // ITER_RANGE_STEP off (--no-iter-range-step): the step of each's loop over a Range and of Integer#step's loop is always
  // the runtime's (mrbbc_it_each, mrbbc_it_next).
  bool no_iter_range_step = false;
  // ITER_RANGE_TEMP off (--no-iter-range-temp): the Range of `(a..b).each { }` is always made
  bool no_iter_range_temp = false;
  // CORE_CONSTS off (--no-core-consts): only --closed-native's names are read once at the start. On, with closed constants,
  // the core classes and modules that every program starts with are among them unless the program assigns the name.
  bool no_core_consts = false;
  // CONST_NARROW off (--no-const-narrow): one call of const_get, const_set or remove_const leaves the whole program without
  // closed constants and constant slots. On, const_get changes nothing, and const_set or remove_const of a literal name keeps
  // only the constants of that name (and the ones read through them) as lookups.
  bool no_const_narrow = false;
  // CORE_FIRST off (--no-core-first): a send of a name the program defines always looks the method up first. On, in a
  // closed program whose definitions of the name cannot be on a core value's chain, an Array, String, Hash or closure
  // receiver of size, length, empty?, first, last, include?, key?, push, clear, getbyte, << or call (a small Integer of <<)
  // runs the builtin with no lookup.
  bool no_core_first = false;
  // CASE_GUARD off (--no-case-guard): a literal of a `when` is tested in place only where the program proves == and === the core's.
  bool no_case_guard = false;
  // --no-core-natives: no native method of a name CORE_FIRST answers is on the class chain of an Array, String, Hash, closure or
  // Integer, so the rule also holds for a name a native has elsewhere (File#size). The runtime raises when one is registered.
  // With --sym-names only (the check compares names).
  bool no_core_natives = false;
  // TOP_DIRECT off (--no-top-direct): a self call of a top-level def always looks the method up. On, in a closed program
  // where the name has that one definition and is no builtin's, a call from a method or a method's block is direct.
  bool no_top_direct = false;
  bool no_send_ic_inline = false;  // SEND_IC_INLINE off: every send site calls mrbbc_find_ic
  // FE_SELF_SITE off (--no-fe-self-site): a method's fast code in place at a call on self (FE_INLINE) tests the class and the
  // slot count of its receiver again, as at any other call, though the body's IVAR_DIRECT guard has tested that object
  bool no_fe_self_site = false;
  // FE_LAST_WRITE off (--no-fe-last-write): fast code that writes keeps an undo entry for every write, also for one past
  // which no way through the code leaves.
  bool no_fe_last_write = false;
  // ATTR_SELF_SITE off (--no-attr-self-site): a call on self of no argument whose name the program has a reader for has
  // no ATTR_SITE cell: it looks the method up (its inline cache is of one receiver object, not of a class)
  bool no_attr_self_site = false;
  // ATTR_SITE off (--no-attr-site): a send of no argument whose name the program has a reader for always looks the method up
  bool no_attr_site = false;
  // ATTR_CLEAR off (--no-attr-clear): an ATTR_SITE cell's code tests the method epoch itself
  bool no_attr_clear = false;
  // CORE_REDEF: a program that defines again a method the core already has (a def or an alias of a core method's name in the
  // body of a reopened core class or module) is lowered, its method being the one that runs (CORE_REDEF_LOWER);
  // --refuse-core-redef refuses it instead. Module mode never refuses it (a module is not the whole program).
  bool refuse_core_redef = false;
  // NUM_SHORT off (--no-num-short): to_i and a two-item literal min/max always call the runtime
  bool no_num_short = false;
  // FLT_ROUND off (--no-flt-round): abs, ceil and floor of an unboxed Float box it and send
  bool no_flt_round = false;
  // CORE_RESULTS off (--no-flow-core-results): a send only core answers, and a comparison, have no kind in type flow
  bool no_flow_core_results = false;
  // CORE_RESULTS_CHECK on (--check-core-results): a test build asserts the lines of mrbbc_core_results.inc after each send
  bool check_core_results = false;
  // UNPACK_KINDS off (--no-unpack-kinds): what a multiple assignment reads from an Array (AREF) has no kind in type flow
  bool no_unpack_kinds = false;
  // UNPACK1_KINDS off (--no-unpack1-kinds): String#unpack1 of a literal number format has no kind in type flow
  bool no_unpack1_kinds = false;
  // INT_ITER_DROP off (--no-int-iter-drop): the value of a block given to times/upto/downto on an unknown receiver is lost
  bool no_int_iter_drop = false;
  // ARRAY_NEW off (--no-array-new): what Array.new gives has no kind in type flow
  bool no_array_new = false;
  // INIT_FREE_BLOCKS off (--no-init-free-blocks): any block or self call of Kernel's in initialize hands self on
  bool no_init_free_blocks = false;
  // MAP_SITES off (--no-flow-map-sites): the Array a literal's map makes has no element kinds in type flow
  bool no_flow_map_sites = false;
  // ITER_PARAMS off (--no-flow-iter-params): the block parameter of a count or a Range literal has no kind in type flow
  bool no_flow_iter_params = false;
  // INT_OPS off (--no-flow-int-ops): an Integer's bit operators, shifts and % have no kind in type flow
  bool no_flow_int_ops = false;
  // NIL_ARITH off (--no-flow-nil-arith): arithmetic on a maybe:Integer has no kind in type flow
  bool no_flow_nil_arith = false;
  bool no_def_rom = false;         // DEF_ROM off: a def table's run is made on the heap (mrbbc_def_table_slice)
  // Constant slots (on by default; --no-static-const turns them off): a GETCONST of a constant the program defines at a site
  // the lowering knows reads a slot that the site's CLASS, MODULE or SETCONST writes (mrbbc_getconst_ds), the lookup only while
  // the slot holds no value; word layouts only, not with --strip-symtab. The slots are no GC roots: a moving collector
  // (MRBBC_GC_MMTK) needs --no-static-const.
  bool static_const = true;
  // Closed constants (on by default; --no-closed-consts turns it off): the closed world's constants are resolved when
  // lowering (an Integer, nil, true or false constant is inlined, a class or a value is one global its definition writes),
  // with no lookup, no check and no cache; word layouts only. Off automatically when the program mutates or hooks constants.
  bool closed_consts = true;
  std::string closed_host;    // --closed-host=FILE: the host's constants (set before RPG2k#initialize runs), read once at its start
  std::string closed_native;  // --closed-native=FILE: the core and host constants (one per line) read once at the start of the program
  std::string static_const_only;  // --static-const-only=FILE: only the constants it lists (full names, one per line) get a slot
  std::string static_const_list;  // --static-const-list=FILE
  std::string sym_map;            // --sym-map=FILE: write "<index>\t<name>" for every entry of mrbbc_symtab (for offline tools under --strip-symtab)
  bool static_const_report = false;  // --static-const-report: the GETCONST sites by how statically they resolve, to stderr
  // UM_PLAIN (--no-um-plain turns it off): in a closed-world program that gives define_method a value as the body and calls
  // instance_method, the runtime makes define_method of an UnboundMethod of a plain def an entry of the def's own number
  // (mrbbc_um_plain), and every call runs whatever number its lookup gives
  bool no_um_plain = false;
  // --attr-link=FILE (ATTR_LINK): the classes whose self calls of the listed names are predicted to find the one method of that
  // name a class_eval block defines (Rails' shared attribute methods), behind VERIFIED_DIRECT's lookup check. Lines:
  // "reader NAME" / "writer NAME" (a name the def's body calls, which tells it from other defs of the name), "class NAME attr...".
  std::string attr_link;
  bool attr_link_count = false;  // --attr-link-count: each predicted call tells the runtime whether its lookup agreed (MRBBC_ATTR_LINK_STATS)
  bool no_const_final = false;     // --no-const-final: a closed-world program may reassign and remove constants (mrbbc_consts_final)
  bool no_const_rom = false;       // CONST_ROM off: a constant's entry is made on the heap (mrbbc_setconst)
  // --no-inline-calls: a direct-bound call of a straight-line method (CALL_INLINE) is lowered as a call, not inlined into the
  // caller's frame
  bool no_inline_calls = false;
  // --no-rt-direct: RT_DIRECT off; the frame link and unlink, the pending-exit check and the cache epochs go through the
  // runtime's functions and the cells' pointers instead of the runtime's state by name (mrbbc_rt_*, mrbrt.h)
  bool no_rt_direct = false;
  // --no-frame-reuse: FRAME_REUSE off; a function with a heap frame does not hand it back at its exit (mrbbc_frame_done), so
  // every heap frame waits for a collection
  bool no_frame_reuse = false;
  // --no-blk-rec-dyn: BLK_REC_DYN off; a literal block given to a compact send whose name has no method that the lowering
  // proved to only yield is a closure of the heap at once, not a record the runtime's send may keep on the stack
  bool no_blk_rec_dyn = false;
  // --no-blk-rec-wide: BLK_REC_WIDE off; a literal block is a record only at a site of a method's or the main program's
  // body without a catch table, not in a block body or a body with rescue or ensure
  bool no_blk_rec_wide = false;
  // --no-kw-rec: KW_REC off; a compact send with literal keywords builds their Hash at the site as before, and a body that
  // only binds its keywords gets a new empty Hash for a call without any
  bool no_kw_rec = false;
  // --thread-state: the runtime's state of one thread of execution is thread-local (a runtime built with MRBBC_THREADS=1): the
  // lowered code declares the names it reaches so (the frame chain, the alias owner, the pending exit, the Float return's
  // request), and keeps reaching them by name. The epochs stay the process's.
  bool thread_state = false;
  // --no-mul-inline: an Integer * goes to the runtime too; its inline path (four range checks) is the longest of the operators.
  bool no_mul_inline = false;
  // --compact, --no-compact: the sites are runtime calls instead of inline fast paths (COMPACT in mrb_lower.cpp): a much
  // smaller output, slower code. -1: on for a program of 20000 bodies or more.
  int compact = -1;
  // --big-endian: the target is big-endian (the code otherwise reads a little-endian word of a String in one load, WORD_LOAD;
  // mrbrt.c refuses a big-endian target without MRBBC_BIG_ENDIAN).
  bool big_endian = false;
  // --ivar-slot-hints (with --no-ic --sym-ids): an ivar site in a method of a class passes the name's slot in the class's
  // layout (mrbbc_getiv_s): no scan of the layout, for one more argument at each site (flash). Attribute accessors of a class
  // (attr_reader, attr_writer) pass theirs the same way (accessor_slot).
  bool ivar_slot_hints = true;
  // --no-ivar-direct: no IVAR_DIRECT (a body's instance variable sites read the slots of self once a guard at its entry has
  // found self's class in the family of the body's class): every site takes its inline cache
  bool no_ivar_direct = false;
  // --no-accessor-slot-hints: accessors take the name lookup under --ivar-slot-hints too. Equal accessor bodies of different
  // slots cannot be merged, so this trades a few percent fewer accessor instructions for flash.
  bool no_accessor_slot_hints = false;
  // --def-rows3 (--sym-ids): 3-byte def table rows (mrbrt.c's mrbbc_def_compact; the runtime built -DMRBBC_DEF_ROWS3=1),
  // for a program that is one module: the runtime keeps one set of the tables they are read with
  bool def_rows3 = false;
  // Pass the names of the symbol, ivar, constant and global calls as indexes into one table (mrbbc_symtab, the *_i
  // runtime calls) instead of addresses of their strings: an immediate in place of a literal-pool word on Thumb.
  bool sym_ids = true;
  bool strip_symtab = true;
  bool no_sym_names = true;
  // --literal-respond-to: the program gives respond_to? only names it wrote, whose strings the table keeps, so a name that is no
  // literal there does not make it keep every method's name. The runtime refuses any other name (MRBBC_RESPOND_WRITTEN).
  bool literal_respond_to = false;
  // --no-private-names: a private or protected method keeps no string for its name, so the NoMethodError of a call that may not
  // reach it shows <sym> in its place.
  bool private_names = true;
  // --no-enumerable-mixin: a class of the program that includes Enumerable gets no methods from it (a call by one of their names
  // is the NoMethodError of an undefined method); it takes the code of mrbbc_enum_wrap out of every such call.
  bool enumerable_mixin = true;
  // --prune-uncalled: the bodies of the methods whose name nothing can call are left out (prune_uncalled_bodies in
  // mrb_lower.cpp says when that is sound). keep_names are names called from outside the program (the natives' mrb_funcall,
  // MRB_SYM, the runtime's calls by name); prune_strict also refuses to prune when a send-like call has a non-literal name.
  bool prune_uncalled = false;
  bool prune_strict = false;
  // --world-enter: each method body mrb_mN reports its start, with its call, to the runtime (mrbbc_world_enter_call) first,
  // so that a compiled program can take the world image (docs/notes/mrbbc-world-image.md) at its entry, as nfcast-rb's
  // interpreter does for any program. The method and block numbers are those of the program lowered without it.
  bool world_enter = false;
  std::vector<std::string> keep_names;
  std::vector<std::string> entry_points;  // Owner#method roots with guarded native entries
  // --module=METHOD_BASE,BLOCK_BASE: an open-world module, one of several lowered apart and loaded into one runtime
  // (nfcast-rb's World; docs/notes/nfcast-rb.md, "Several modules and run-time definitions"). Its method numbers start at
  // method_base and its block numbers at block_base (past the numbers of the modules loaded before it); a send of a name it
  // does not define is looked up at run time (another module's or a native method, or NoMethodError) instead of refused;
  // `initialize` is always looked up so; and a method the lookup finds outside the module's own numbers is run by the
  // runtime's dispatch (mrbbc_native_user_call, which hands it to the module that has it). The names other modules define
  // are given as native_methods. Off (the default), the output is the closed program's, unchanged.
  bool module_mode = false;
  int method_base = 0, block_base = 0;
  // --trace-reflection: each reflective call site of a method body (a send, __send__, public_send, method, ... with a name
  // argument: kTracedReflection in mrb_lower.cpp) reports the name it is called with to the runtime (mrbbc_world_site), which
  // the world dump lists under reflective_sites (docs/notes/mrbbc-world-dump.md). Only scripts/mrbbc-world-dump.rb sets it.
  bool trace_reflection = false;
  // --source-positions: each function keeps the line it is at (the line of its last call) in a register of its own, and its
  // record of the collector (MrbbcGCFrame, the runtime built with MRBBC_SOURCE_POSITIONS=1) names the file and that
  // register, so the runtime can say where the program is (mrbbc_source_positions: caller, a native's location). Needs the
  // program's debug information (mrbc -g). Off (the default), the output is unchanged.
  bool source_positions = false;
  // --coverage-map=FILE: emit mrbbc_cov_hit(site_id) at every lowered source line and write site_id<TAB>file<TAB>line
  // entries to FILE (used with MRBBC_COVERAGE_OUT at run time for line coverage).
  std::string coverage_map;
};

// Kernel's module functions called on the Kernel constant (`Kernel.puts x`, `Kernel.format(...)`) become self calls
// (SEND -> SSEND, the same operands): mruby 4.1 and CRuby run Kernel's function, which the lowering already lowers as a
// self call of a name the program does not define. Rewritten only where that is the same call: the receiver register was
// last written by a GETCONST of Kernel in straight-line code, the program never makes or assigns the constant Kernel,
// and no def, singleton def or alias of the program has the name. Returns the number of calls rewritten.
std::size_t kernel_calls_as_self_calls(mrb::Module &module);

// Where mruby's codegen loses the block a super passes on, or the block of a def without parentheses (`def f = expr`), the
// bytecode is put right in place, before any other pass.
void repair_super_blocks(mrb::Module &module);

// Renames the constants of each `class << OBJ` body of an object the enclosing body made (`OBJ = Object.new`) to names of
// the site's own, which the lowering keeps as Object's: the body, its defs and its blocks read them as before.
void scope_object_singleton_constants(mrb::Module &module);

// The gems of the build (options.gems, gems_set, without_gems) the module can leave out: taken out together (with the
// gems that depend on them, which are listed too), they hide no method or class the program can name, so its lowering is
// the same without them. Empty, with *why set, when the program may name any method (it makes Symbols at run time and
// calls methods by name, or it is one --module of several). --unused-gems prints them; --without-unused-gems takes them
// out (docs/notes/mrbbc-pathb.md).
std::vector<std::string> unused_gems(const mrb::Module &module, const LowerOptions &options = {}, std::string *why = nullptr);

// The IR module of the main program (the root irep). Throws Refused, or std::runtime_error for a malformed irep.
std::string lower_module(const mrb::Module &module, const std::string &source_name, const LowerOptions &options = {});

// Every refusal of the module, one line each ("<function> (<method name>): refused: ..."), instead of stopping at the
// first: a census of what the lowering still lacks. No IR is produced. A body whose scan cannot go on past a refused
// instruction is reported as "stopped:" and the other bodies are still scanned. *functions, when given, is set to the
// number of functions scanned.
// *owners, when given, receives one line per method body: "method <name> owner=<cref> super=<superclass>" (--report-owners),
// the owner the method is defined in and the superclass of that class ("-" when the method is not in a class, "?" when the
// superclass is not a constant). Only the collection runs for it; the refusals are still computed.
std::vector<std::string> report_refusals(const mrb::Module &module, const LowerOptions &options = {},
                                         std::size_t *functions = nullptr, std::vector<std::string> *owners = nullptr);
// --report-facts: the receiver facts of each send (one line per send; the analysis of the type facts, no output of IR).
std::vector<std::string> report_facts(const mrb::Module &module, const LowerOptions &options = {});

}  // namespace mrbbc

#endif  // NFCXX_MRBBC_LOWER_HPP
