# Why a program has a `.want`

Kept out of `run.sh`: the reason each `NAME.want` holds something other than the pinned mruby's run of the program.

NAME.want next to a program (lower/NAME.rb or lower/rterr/NAME.rb) is its expected output (for a value program, its stdout;
for an uncaught error, its last stderr line after the "file:line: " prefix) instead of the pinned mruby's run. It is for a
program the pinned mruby build cannot run: that build has no send, public_send or instance_variable_get (mruby-metaprog
is not in its gem set). Each .want is the pinned run of the same file with send and public_send rewritten to __send__ (the
same result for a public method; send_splat, the splat forms, too), checked by hand where the rewrite does not apply. Two more kinds: a program whose
value the runtime takes from CRuby where mruby differs or lacks the method (int_invert_big, sort_block_result, sclass_object_const_own, sclass_attr_computed, sclass_dyn_attr, module_self_initialize, alias_in_block, method_missing_blocks, builtin_block_forms, each_object, to_enum_splat, sclass_ivar, sclass_body_vars, kernel_hash, format_keywords, lambda_block_return, send_own_method, global_aliases, hash_eql_keys, attr_const_names, key_error_class, exception_unraised_backtrace, array_min_by_count, max_by_array, splat_set, regexp_u_flag, ary_splice, format_more,
float_to_s, module_function_mode, def_table_runs, def_rom_chain, builtins_qbe, sym_block_more, struct_inspect, pack_hex, respond_b, allocate_class, global_variables_defined, setmcnst_colon3, respond_object_methods, object_inspect_default, remove_const_value, visibility_method_defined, cmp_float_array, range_string, range_generic, module_eval_any_receiver, math_fns, math_two_args, regexp_match_at, sort_by_arrays,
bool_ops_struct_keys, regex_block_forms, ary_fill, int_bitref, complex_ops, complex_palette, int_shift_floor, obj_opsend
(its `1 + n` with an object whose coerce returns an N: CRuby's N, where the pinned mruby raises TypeError): CRuby's value;
regex_block_forms is CRuby's run, whose $+ is the last group that matched; the pinned mruby has no Integer#[] and no
Complex, its fill runs out of memory on a Range past the end, and its >> of a negative Bignum truncates toward zero; rterr/transpose_size, rterr/tr_range, rterr/fill_range and rterr/complex_not_real:
CRuby's error, which mruby gives without the sizes or does not raise or have),
a String inspect with a \xNN escape (CRuby's upper-case hex, otherwise the pinned mruby's run), and the Method objects
(method_objects, method_objects_eq, rterr/method_undefined, rterr/method_arity, rterr/method_singleton_arity: CRuby's
run, as the pinned build has no mruby-method gem; the NameError message is mruby-method's too). The closed world's own
answers have a .want too: require_noop (a require is a no-op giving false), rterr/require_type, rterr/kernel_eval and
rterr/kernel_eval_type (eval raises NotImplementedError; its TypeError is CRuby's), rterr/class_eval_string_self (a self
call's class_eval of a String raises the same), rterr/file_binread_unhosted and rterr/process_unhosted
(host I/O and child processes without the libuv runtime); optcarrot_core_more is CRuby's run (the pinned build has no Integer#[], String#sum or
Hash#compare_by_identity). The case-mapping options (str_case_options and rterr/str_case_option_*: the pinned mruby's
case mappings take no option) are CRuby's run and errors; rterr/str_case_option_unmapped is the closed world's
NotImplementedError for a non-ASCII character it does not map, and rterr/str_case_option_frozen has the runtime's (mruby's)
FrozenError text. fstring_literal_site and fstring_literal_compare are CRuby's runs (the pinned mruby ignores
`# frozen_string_literal: true`; the runtime makes one frozen String per literal site, as CRuby does), and rterr/str_slice_after_mutation is the closed world's
NotImplementedError for String#[start, length] of a non-ASCII String.
time_utc_fields, time_strftime, time_arith, time_errors, time_local_invariants and rterr/time_* are CRuby's values and
errors (the pinned mruby build has no Time; the runtime's is CRuby 4.0's); time_local_invariants prints only what holds in every TZ, so it passes whatever the TZ of the run.
meta_alias_string_kept is CRuby's value (the pinned mruby has no private_class_method).
ssa_build_runtime is CRuby's value (the pinned mruby's unpack("m0") is not strict, and its 2**70 is not an Integer).
stop_iteration_bare and rescue_ensure_reraise are CRuby's result: the pinned mruby turns a bare raise in a rescue into
RuntimeError. class_body_defined is CRuby's value: the pinned mruby's parser has no defined? of a constant.
def_table_rows_changed is CRuby's run (the pinned mruby has no mruby-metaprog or mruby-method).
private_constant, const_rom_chain, const_rom_objects, const_rom_strings, scoped_const_cache and rterr/private_constant_* are CRuby's run and errors (the pinned mruby has no private_constant);
rterr/sclass_protected_call is the runtime's NoMethodError in mruby's wording (the pinned mruby does not check the
visibility of a singleton method).
sdef_send_cache and tenured_objects are CRuby's runs (the pinned mruby has no singleton_class).
const_rom_strings_core_include is CRuby's run (the pinned mruby has no `include` at the top level).
digest_sha256 and digest_program_defined are CRuby's run (the pinned mruby has no Digest and no require).
scoped_included_class is CRuby's run (mruby does not find a nested class of an included module through A::Name).
visibility_protected_inside is mruby 4.1's and CRuby's value: a protected method is callable with an explicit receiver
from a self that is a kind of its owner (the pinned mruby 4.0 refuses it).
enum_multi_values and rterr/enum_multi_lambda are CRuby's run and error (mruby yields an each_with_index Enumerator's pair as
two values to select and find too); proc_arity is CRuby's run (the pinned mruby lists a proc's required parameters as
req and has no Method#parameters).
class_block_return, rterr/class_block_return and hashcat_to_hash are CRuby's run: the pinned mruby ends a class body at a
return in its block (CRuby raises LocalJumpError) and does not convert `**obj` with to_hash.
super_blocks, sup_blk2_nil, sup_blk_noblock, zsuper_keywords, zsuper_kw_required, zsuper_rest_kw and endless_def_block are CRuby's run: from a block, the pinned
mruby's super passes no block; its zsuper passes the keywords' values at the entry, or only the `**` hash, and no block when
there are keywords; and a def without parentheses keeps no register for its block.
define_method_super, define_method_block_param, define_method_yield, define_method_break, rterr/define_method_zsuper,
class_new_block, struct_new_block and singleton_class_alias are CRuby's run and error: the pinned mruby has no
define_singleton_method, Struct or singleton_class, passes no block to a define_method body's super, has no zsuper error,
differs on block_given? and yield in a define_method body made in a method, and ignores a bare private in a Class.new block.
module_function_initialize and struct_new_named are CRuby's run: the pinned mruby has no Struct, and its
`module_function` leaves a function named `initialize` private on the module.
data_define, module_new_block and class_eval_block are CRuby's run: the pinned mruby has no Data, ignores a bare private or
module_function in a block, and has no class_exec. instance_exec_block, to_enum_each, setconst_block and
singleton_class_calls are CRuby's run too: the pinned mruby has no instance_exec, class_exec or singleton_class, and its
Enumerator is not lowered (to_enum's each gives the method's value in both). instance_exec_kw and rterr/instance_exec_kw_arity
are CRuby's run and error too (instance_exec with keyword arguments), and so are singleton_class_prepend and
rterr/singleton_class_prepend_class (the pinned mruby has no singleton_class).
rterr/class_prepend_included is the closed world's NotImplementedError (a module prepended that the ancestors already
have), and rterr/file_stat_unhosted the host's (File.stat without the libuv runtime).
rterr/sup_mismatch is CRuby's error message ("for class B"; the pinned mruby says "for B").
core_forms_more, rterr/ary_sample_negative and rterr/cvar_get_bad_name are CRuby's run and errors (the pinned mruby has no
Array#sample or class_variable_get, and its rand(2.5) is a Float where CRuby's Kernel#rand truncates the limit).
rescue_around_ensure and rescue_around_ensure_block are CRuby's run: the pinned mruby's $! is nil in a rescue clause whose
error passed through an ensure clause, and a `next` that an ensure inside a rescue in a while loop holds ends its method with
nil there (the rest of their values is the pinned mruby's too). sclass_class is CRuby's run: the
pinned mruby has no Module#name (CRuby names a class of a singleton class "#<Class:0x...>::Name"; the test normalizes the address).
file_path_methods and rterr/file_join_type, rterr/file_join_recursive, rterr/file_dirname_level and
rterr/file_exists_removed are CRuby's value and errors (the pinned mruby has no File; the .want of an error message with a
colon holds what follows its last ": ", as the comparison takes it); rterr/dir_glob_unhosted is the closed world's
NotImplementedError (Dir needs the libuv runtime; tests/bc2cpp/mrbbc_uv.rb runs it hosted).
clamp_values and rterr/clamp_* are CRuby's run and errors (the pinned mruby has no clamp); truncate_digits,
keep_if_select_bang and exception_backtrace are CRuby's value (the pinned mruby's Float#truncate(2) of 0.29 is 0.28, its
select! keeps the rejected elements when the block breaks, and its Exception#exception clone has no backtrace).
catch_throw, exception_cause, reflect_cvar_methods, caller_locations, random_seeded, random_props, lazy_chains and
rterr/throw_uncaught, rterr/raise_cause_*, rterr/cvar_get_*, rterr/const_set_name, rterr/remove_ivar_missing,
rterr/caller_negative, rterr/random_rand_zero, rterr/sample_negative and rterr/lazy_take_negative are CRuby's run and
errors: the pinned mruby has no catch, no Exception#cause, no mruby-metaprog, no caller, another generator than CRuby's
MT19937 (random_seeded compares CRuby's seeded numbers; random_props only properties of unseeded ones) and no lazy;
exception_cause and caller_locations print only properties that hold for CRuby's locations and the runtime's stand-in.
uri_parse, uri_classes, uri_errors, uri_setters, uri_merge, uri_www_form and rterr/uri_invalid, rterr/uri_component and
rterr/uri_relative_merge are CRuby's run and errors (CRuby's uri library; the pinned mruby has no URI); rterr/uri_ftp is
the closed world's NotImplementedError for a URI of the ftp scheme.
set_core, set_enum, mutex_monitor, eql_hash_keys, rterr/set_* and rterr/mutex_* are CRuby 4.0's run and errors (the
pinned mruby has no Set, Mutex or Monitor, and its uniq and intersect? compare with ==); send0_more_preds is CRuby's
value ([1].intersect?([1.0]) is false: CRuby compares by hash and eql?, the pinned mruby's by ==).
set_time is CRuby's run (Times in a Set, uniq and Hash keys: equal instants hash and compare alike).
str_affix_splat, kernel_conv_exception, respond_to_self, kernel_putc, rterr/str_squeeze_type, rterr/str_codepoints_invalid
and rterr/kernel_putc_type are CRuby's run and errors (the pinned mruby has no Symbol#end_with? or exception: keyword,
squeezes bytes, not characters, gives -1 for a broken byte of codepoints, writes a Symbol's first character with putc, and
words its TypeError differently); refl_inherit, refl_main, refl_respond_to,
visibility_attr and visibility_default are CRuby's value too: respond_to? without include_all is false for a private
method (the pinned mruby counts it).
obj_noescape_meta is CRuby's value (the pinned mruby has no send, public_send or instance_variable_get/set).
string_new_binary is CRuby's value (String.new's ASCII-8BIT result and its encoding: and capacity: keywords).
string_index_utf8_each_line is CRuby's value, printed as the driver prints bytes (the pinned mruby counts bytes).
string_slice_bang_utf8 is CRuby's value, printed as the driver prints bytes (the pinned mruby counts bytes).
struct_to_a is CRuby's value (the pinned mruby has no Struct).
struct_deconstruct_keys is CRuby's value (the pinned mruby has no Struct).
struct_init_super is CRuby's value (the pinned mruby has no Struct).
exception_new and exception_new_nil_message are CRuby's value (an exception made with nil reports its class name);
exception_equal and exception_class_exception are CRuby's run.
exception_class_exception_args and exception_class_exception_args_own are CRuby's run.
exception_inspect is CRuby 3.3's value (the pinned mruby's Exception#inspect is `message (Class)`; a message with a newline prints as the String's inspect, as the reference CRuby 3.3.6 does).
exception_nil_message_equal is CRuby's value (the pinned mruby's Exception has no `==` of class, message and backtrace).
hash_inspect_recursive is CRuby's value (Integer keys and no spaces, so the text does not depend on the Hash#inspect form).
instance_methods_def_only is CRuby's value (the lists are sorted: CRuby's order is its method table's, not the definition order).
method_name_at_runtime and respond_to_literal_names are CRuby's value (the pinned mruby counts a private method in `respond_to?` and has no `instance_method`).
method_defined_visibility, kernel_method_visibility and meta_query are CRuby's value (the pinned mruby's `method_defined?` counts a private method).
respond_to_alias_runtime_name (the pinned mruby counts a private method in `respond_to?`), respond_to_unbound_runtime_name (it has no `instance_method`) and respond_to_alias_method_runtime_name are CRuby's value.
remove_method_runtime_name, undef_method_runtime_name, alias_method_runtime_name, visibility_runtime_name, module_function_runtime_name and define_method_runtime_name are CRuby's run.
exception_class_exception_splat is CRuby's run.
enum_kept_then_block is CRuby's run.
send_remove_method_bound, send_alias_method_bound, send_visibility_bound and send_visibility_runtime_name are CRuby's run.
send_undef_method_bound is CRuby's run.
literal_run_method_names and undef_self_call are CRuby's run.
send_decl_runtime_name and send_decl_binding are CRuby's run.
alias_builtin_arity is CRuby's value (the pinned mruby's `respond_to?` counts a private method).
attr_value is CRuby's value (the pinned mruby's attr_reader gives nil).
inject_builtin_name is CRuby's run.
method_defined_core is CRuby's value (the pinned mruby's `method_defined?` counts a private method).
compact_sends is CRuby's run (the pinned mruby refuses a protected method with an explicit receiver). string_sub_hash,
string_subclass_bang and data_instance_method are CRuby's run (a String subclass's own methods, a Hash's default proc in
gsub, and Data are not in the pinned mruby).
singleton_methods is CRuby's run (the pinned mruby lists other names), with the closed world's NotImplementedError for the
list of a core class's singleton methods. cvar_lexical_scope is CRuby's run (the pinned mruby looks a class variable up from self's class). blockless_filters is
CRuby's run: the pinned mruby lacks the Enumerators of `filter_map`, `reject` and the others without a block.
visibility_splat is CRuby's run (the pinned mruby has no private of a computed list and no module_function visibility).
arity_error_messages, define_method_static, send_ic_counts and rterr/new_optional_arity, rest_post_arity, arg_shape_rest_arity, kw_kd_noargs, kw_opt_count, kw_positional_arity, opt_new_many, opt_too_few, opt_too_many, prm_arity_post, vrest_arity, kw_missing, kw_unknown and vrest_kwarg are CRuby's run (the pinned mruby's arity error names the required count only, and its keyword errors name the keyword without the colon); rterr/zsuper_kw_missing is the pinned mruby's error (CRuby raises none) in that wording.
exception_object_message and rterr/exception_object_message are CRuby's run.
arity_error_keywords and rterr/arity_required_keywords are CRuby's run (the pinned mruby's arity error names the required count only).
missing_keywords and rterr/kw_missing_all are CRuby's run (the pinned mruby names the first missing keyword only, without the colon).
alias_builtin_redefined is CRuby's run.
attr_explicit_receiver is CRuby's run.
metadef_receiver is CRuby's run.
alias_builtin_zero and rterr/visibility_type, visibility_type_nil, visibility_type_module and visibility_type_true are CRuby's run (the pinned mruby's TypeError of a visibility name is `wrong argument type Integer (expected Symbol)`).
kernel_lambda_strict is CRuby's run.
enum_kept_collection is CRuby's run (the program defines StopIteration itself).
hash_select_block_args, hash_reject_bang and stop_iteration_builtin are CRuby's run (mruby gives a one-parameter block of Hash#select the pair).
hash_enumerable, range_enumerable, struct_index and singleton_computed_name are CRuby's run.
core_method_lists is CRuby's run.
sym_name_builtins is CRuby's run.
define_method_super_none is CRuby's run (the pinned mruby refuses super in a define_method body of a class body; a bare `super` there is lowered as `super()`, since mrbc writes both alike).
zsuper_deep_block, enum_count_block, array_max_arity, int_digits_pow, proc_curry_compose and method_builtin_object are CRuby's run (the pinned mruby's super in a block passes no block, and it has no min(n), curry, digits or Integer#method).
exception_own_message and rterr/exception_own_message and exception_own_to_s are CRuby's run (the pinned mruby's message does not call a program's to_s).
looked_up_name_order is CRuby's run (the pinned mruby's Integer#+ does not call coerce).
array_filter_block, array_filter_map_block, array_flat_map_block, array_reject_block, array_select_block, collection_block_before_receiver and collection_block_type of rterr/ are CRuby's errors (the pinned mruby words it `can't convert Integer into Proc`), and iter_any_pattern_block is CRuby's run.
float_ary_sum is CRuby's run (the pinned mruby's sum does not compensate, so `[1e308, 1e308].sum` is Infinity there, NaN in CRuby).
core_int_more, core_sum_more, core_range_more, core_hash_more, core_array_more, core_string_more and core_more_own_names are CRuby's run (the pinned mruby lacks many of the methods).
array_case_eqq, inherited_hook, cvar_lexical, block_to_proc and size_loops_new are CRuby's run.
core_batch_enum, core_batch_values, exception_fields, implicit_conv, enumerable_mixin and builtin_errors are CRuby's run (3.4's inspect; a NoMethodError names the receiver's class).
array_drop_coercion, array_flat_map_coercion, enum_flat_map_coercion, int_shift_object, kwsplat_nil, array_max_comparison, max_by_array, int_rshift_float_range and int_shift_overflow are CRuby's values (the pinned mruby raises).
The rterr/ programs whose .want is a conversion, frozen, index, shift, fiber or comparison message are CRuby's errors.
nil_range, ensure_int, fiber_exception, fiber_transfer_errors, join_mruby_coercion, kwsplat_empty and local_jump_error_rescue are CRuby's runs (its `__to_int` and `&nil` lines aside).
join_strs has CRuby's error message, and range_values its `(nil..nil)`; the rest of both is the pinned mruby's (sizes count bytes there).
core_subclass_super and core_subclass_super_more are CRuby's run (mruby's Array#inspect answers "[...]" to a super in inspect, and its Array subclass takes no instance variable).
packed_struct, packed_struct_mixed, packed_direct, packed_direct_names, packed_direct_undef, packed_direct_view, packed_direct_elem and rterr/packed_struct_ivar_set use `Struct.packed`, an extension of mrbbc no Ruby has
(docs/notes/mrbbc-packed-struct.md): the value programs are CRuby's run with `tools/mrbbc/packed_struct.rb` loaded (its
definition of the method), and the error is the closed world's NotImplementedError.
packed_struct_array, packed_struct_array_mixed (its arrays and views), packed_atomic and packed_atomic_mixed (shared arrays, atomic operations) are CRuby's run with the same file loaded, and so are
the errors of rterr/packed_struct_view_set, rterr/packed_struct_view_unfrozen and rterr/packed_struct_array_other.
string_bytesplice, word_store, word_store_redefined, word_store_own_splice, word_store_other_class and pack_bignum are CRuby's: mruby's
bytesplice counts characters in its errors, and its pack refuses an Integer past 64 bits.
word_load is CRuby's: mruby's unpack1 refuses an unsigned 64-bit Integer past 2^63 (RangeError).
sort_large and sym_block_kept are CRuby's: mruby has no tally or each_cons in this build, and its sort is not stable.
fast_entry_inline, const_site, dyn_attr_ic and dyn_send_cache are CRuby's: this build of mruby has no send, instance_variable_set, remove_const or
const_set.
send_splat_self, dyn_attr_kept and bind_any_count are CRuby's too: mruby has no send, instance_variable_set or public_send here, and it gives
a lambda any count of arguments.
attr_link is CRuby's run (the pinned mruby has no `instance_method`).
type_flow_method_literal is CRuby's run (the pinned mruby has no `method`).
type_flow_send_guard and rterr/type_flow_send_guarded are the closed world's own answers: the values are CRuby's, and the
refusals of a computed send of a guarded name (COMPUTED_SEND_GUARD) are the runtime's NotImplementedError.
type_flow_ivar_set, type_flow_ivar_set_other, type_flow_runtime_readers, type_flow_method_builtin and
type_flow_method_computed are CRuby's runs
(the pinned mruby has no instance_variable_set and no `method`).
type_flow_alias_send is CRuby's run (the pinned mruby has no `send`).
rterr/type_flow_method_guarded is the runtime's NotImplementedError, as rterr/type_flow_send_guarded.
float_to_i_short is CRuby's run (the pinned mruby rounds a large Float's digits differently and gives nil for NaN and the infinities).
attr_clear is CRuby's run (the pinned mruby has no Struct).
attr_site is CRuby's run (the pinned mruby has no Struct).
flt_conv is CRuby's run (the pinned mruby rounds a large Float's digits differently and gives nil for NaN and the infinities).
type_flow_literal_send is CRuby's run (the pinned mruby has no `send`).
struct_wide is CRuby's run (the pinned mruby has no Struct).
int_short_ways is CRuby's run (the pinned mruby has no clamp).
ret_fact_builtin is written by hand (Struct.packed is this runtime's; the values are the ones the layout gives).
attr_site_rest is CRuby's run (kept beside attr_site's).

attr_self_site is CRuby's run (the pinned mruby has no Struct).

flonum is CRuby's run: the pinned mruby prints 15 digits and answers 0.0 and -0.0 as Hash keys differently.

CORE_REDEF_LOWER: chr_local_own, float_across_calls, flow_append_own, own_sum_own, reopen_ary_index_call and the
core_redef_ops, core_redef_each, core_redef_enum and core_redef_enum_self programs are CRuby's runs. They redefine an operator or a collection's
each, and CRuby runs the program's method where the pinned mruby's operator instructions and builtins run their own.
- `core_results.want`: the pinned mruby differs on Bignum `~` and on a large Float's `floor`; the output matches CRuby but for
  `frozen?` of a Bignum (false here).
- `core_results_math.want`: the pinned mruby has no Math.
