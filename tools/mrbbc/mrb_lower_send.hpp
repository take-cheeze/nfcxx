// Part of mrb_lower.cpp (included there, inside its anonymous namespace): the lowering of a send (SEND_CALL and SEND_ROWS,
// lower_send, and the send family: send, __send__ and public_send).

// recv's method_missing(:name, ...) of a call no method answers (argv: the receiver, the positional arguments, then the
// keyword Hash of a call with keywords, k != 0)
// A compact send (mrbbc_send_ic, mrbrt.c): the call, into id. finder is 0 (any method), 1 (an explicit receiver's, checked
// against self) or 2 (any, and no method raises); miss is what no method does (0: id is -1, for the site's builtins; 1:
// method_missing's call; 2: no_method; 3: send_fail, pub for public_send); mm is 1 for mrbbc_mm_wanted first, 2 for
// mrbbc_mm_wanted_self. blk is empty for a call without a block.
// KW_REC: whether the compact send being emitted may take its k literal keywords as the pairs in the caller's registers
// (mrbbc_send_ic_kw), and if so the Hash's code is taken out of the body (made blank: the places after it stay where they
// are). The Hash was built by this instruction's emit_kwargs for the vector the send passes, its code is still where it was
// written, and nothing between it and the send calls, branches, lands or names the vector: the send is the first reader
// of the keywords, and it runs whenever that code did. The pairs are in consecutive registers of the frame (an inlined
// body's map may scatter them), above the locals: nothing writes them while the callee runs. The runtime writes argv[n + 1] itself: the record for a method of mrbbc_kw_direct, the
// Hash for anything else, before any other code of the site reads the vector.
bool kw_rec_send(Ctx &c, const CallArgs &ca, unsigned k) {
  if (!kw_rec_on() || g_report != nullptr || k == 0 || k > 7 || c.kw_pc != c.pc || c.kw_k != k) return false;
  if (ca.argv != "$\"" + c.kw_argv + "\"") return false;
  if (c.kw_idx < c.irep.nlocals) return false;  // (the pairs are the call's own registers, which no block writes)
  if (c.regmap != nullptr) {
    for (unsigned j = 0; j < 2 * k; ++j) {
      if (c.kw_idx + j >= c.regmap->size() || (*c.regmap)[c.kw_idx + j] != (*c.regmap)[c.kw_idx] + j) return false;
    }
  }
  const std::string &text = c.body.text();
  if (static_cast<std::size_t>(c.body.tellp()) != text.size()) return false;
  if (c.kw_at + c.kw_code.size() > text.size() || text.compare(c.kw_at, c.kw_code.size(), c.kw_code) != 0) return false;
  const std::string between = text.substr(c.kw_at + c.kw_code.size());
  for (const char *bad : {"(call ", "(label ", "(goto ", "(if ", "(return", "(set "}) {
    if (between.find(bad) != std::string::npos) return false;
  }
  if (between.find(ca.argv) != std::string::npos) return false;
  std::string all = c.body.take();
  for (std::size_t i = c.kw_at; i < c.kw_at + c.kw_code.size(); ++i) {
    if (all[i] != '\n') all[i] = ' ';
  }
  c.body.str(std::move(all));
  c.body.seekp(0, std::ios_base::end);
  c.kw_pc = SIZE_MAX;
  return true;
}

void emit_send_ic(Ctx &c, const std::string &id, int finder, int miss, bool pub, int mm, const std::string &name,
                  const std::string &ret, const CallArgs &ca, unsigned n, unsigned k, const std::string &blk) {
  Shared &sh = c.sh;
  sh.user_call_kw = true;
  const long meta = finder | (miss << 2) | (pub ? 16 : 0) | (mm << 5) | (k != 0 ? 128 : 0) | (static_cast<long>(n) << 8);
  const std::string ic = send_ic(sh);  // (before the name: EVAL_ORDER)
  const std::string tail = " @\"" + symbol_data(sh, name) + "\" " + ic + "))";
  if (k != 0 && kw_rec_send(c, ca, k)) {
    c.line("(let " + id + " int (call int &\"mrbbc_send_ic_kw\" (const long " + num(meta) + ") " + c.reg(0) + " " + ret + " " +
           ca.argv + " " + (blk.empty() ? nil_block(c, "") : blk) + " @\"" + symbol_data(sh, name) + "\" " + ic + " " +
           c.reg(c.kw_idx) + " (const long " + num(k) + ")))");
    return;
  }
  if (blk.empty() && k == 0 && ca.argv == ret) {
    c.line("(let " + id + " int (call int &\"mrbbc_send_ic\" (const long " + num(meta) + ") " + c.reg(0) + " " + ret + tail);
    return;
  }
  c.line("(let " + id + " int (call int &\"mrbbc_send_ic_blk\" (const long " + num(meta) + ") " + c.reg(0) + " " + ret + " " +
         ca.argv + " " + (blk.empty() ? nil_block(c, "") : blk) + tail);
}

// What follows a compact send: a number below 0 is a pending exit (kSendIcUnwind), which the block's site or the unwind exit
// takes, or, at a site with a fallback (fb, its lines), no method.
constexpr int kSendIcUnwind = -3;
void emit_send_ic_tail(Ctx &c, const std::string &id, bool has_blk, const std::string &dst, std::size_t next_pc,
                       const std::string &fb) {
  const bool checks = !(c.kind == Kind::Main && !c.sh.top_return);
  if (fb.empty() && !has_blk && !checks) return;
  const std::string neg = c.fresh();
  c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
  if (fb.empty() && !has_blk) {
    emit_unwind_exit(c, neg);
    return;
  }
  c.line("(if " + neg + " (then");
  if (!fb.empty()) {
    const std::string u = c.fresh();
    c.line("(let " + u + " bool (eq int " + id + " (const int " + num(kSendIcUnwind) + ")))");
    c.line("(if " + u + " (then");
  }
  if (has_blk) emit_block_site(c, dst, next_pc);
  else if (checks) emit_unwind_exit(c, "(const bool 1)");
  if (!fb.empty()) {
    c.line(") (else");
    c.body << fb;
    c.line("))");
  }
  c.line("))");
}

void method_missing_line(Ctx &c, Shared &sh, const std::string &name, const std::string &ret, const CallArgs &ca,
                         const std::string &blk, unsigned k) {
  const std::string head = ret + " " + ca.argv + " " + blk + " " + ca.argc;
  // (a splat whose last Hash ruby2_keywords flagged gives keywords with no pair at the site: ca.kw is that flag then)
  if (k == 0 && ca.kw.compare(0, 1, "%") != 0) {
    c.line("(eval (call void &\"mrbbc_method_missing\" " + head + " @\"" + symbol_data(sh, name) + "\"))");
    return;
  }
  sh.user_call_kw = true;
  c.line("(eval (call void &\"mrbbc_method_missing_kw\" " + head + " " + ca.kw + " @\"" + symbol_data(sh, name) + "\"))");
}

// SEND_CALL: a builtin lower_send runs as one runtime call on the registers of the call: the runtime's entry, its arguments
// (emit_send_call), the code a 'c' argument passes, what follows the call ('u': the unwind check, where the entry may run
// the program; 'b': the block's site; 'B': the block's site when the call has one; 'U': that, else the unwind check; 'k': the call is emit_call_checked's), and
// the prefix of the frame slots an argument vector or a nil block takes.
struct SendCall {
  const char *fn, *args;
  int code;
  char after;
  const char *slot = "";
};
// The call a SendCall is written for: R[a] is the receiver and the result, n and k the argument and keyword counts.
struct SendSite {
  const std::string &name, &pc;
  unsigned a, n, k, blk_reg;
  bool has_blk;
  std::size_t next_pc;
};
// SEND_ROWS: the builtins that are a SendCall for a name (or names, separated by spaces), a block (0: none, 1: one, 2: either)
// and a range of argument counts (lo..hi), without keywords. lower_send's chain tries the rows after new, include and the
// zero-argument builtins and before every other arm, so a row must not have the name, block and count of an arm that is to win.
struct SendRow {
  const char *names;
  char blk;
  unsigned char lo, hi;
  SendCall call;
};
const SendRow kSendRows[] = {
    {"method", 0, 1, 1, "mrbbc_method_new", "rr1", 0, ' '},
    // Method#owner, receiver and to_proc
    {"owner", 0, 0, 0, "mrbbc_method_query", "rrc", 1, ' '},
    {"receiver", 0, 0, 0, "mrbbc_method_query", "rrc", 2, ' '},
    {"to_proc", 0, 0, 0, "mrbbc_method_query", "rrc", 3, ' '},
    {"source_location", 0, 0, 0, "mrbbc_method_query", "rrc", 4, ' '},
    // [] of no argument or of three or more: no Array, Hash or String builtin takes these, a Proc or a Method does
    {"[]", 0, 0, 0, "mrbbc_aref_any", "rvC", 0, 'u', "a"},
    {"[]", 0, 3, 14, "mrbbc_aref_any", "rvC", 0, 'u', "a"},
    {"instance_method", 0, 1, 1, "mrbbc_instance_method", "rr1c", 0, ' '},
    {"public_instance_method", 0, 1, 1, "mrbbc_instance_method", "rr1c", 1, ' '},
    // (a block is ignored, as mruby's does; the elements' to_s may run the program)
    {"join", 2, 1, 1, "mrbbc_join", "rr1", 0, 'u'},
    // start_with? and end_with? of any number of prefixes (each must be a String), or of a splat's Array of them
    {"start_with?", 0, 15, 15, "mrbbc_str_any_splat", "rr1c", 0, ' '},
    {"end_with?", 0, 15, 15, "mrbbc_str_any_splat", "rr1c", 1, ' '},
    {"start_with?", 0, 0, 14, "mrbbc_str_any", "rvNc", 0, ' ', "str"},
    {"end_with?", 0, 0, 14, "mrbbc_str_any", "rvNc", 1, ' ', "str"},
    {"squeeze", 0, 0, 14, "mrbbc_str_squeeze", "rvNc", 0, ' ', "sqz"},
    {"squeeze!", 0, 0, 14, "mrbbc_str_squeeze", "rvNc", 1, ' ', "sqz"},
    {"codepoints", 0, 0, 0, "mrbbc_str_codepoints", "rr", 0, ' '},
    {"grapheme_clusters", 0, 0, 0, "mrbbc_str_grapheme_clusters", "rr", 0, ' '},
    {"each_grapheme_cluster", 0, 0, 0, "mrbbc_str_grapheme_clusters", "rr", 0, ' '},
    {"scrub", 0, 0, 1, "mrbbc_str_scrub", "rron", 0, ' '},
    {"scrub!", 0, 0, 1, "mrbbc_str_scrub_bang", "rron", 0, 'u'},
    {"setbyte", 0, 2, 2, "mrbbc_str_setbyte", "rr12", 0, ' '},
    {"bytesplice", 0, 3, 3, "mrbbc_str_bytesplice", "rr123", 0, ' '},
    {"instance_eval", 1, 0, 0, "mrbbc_instance_eval", "rrb", 0, 'b'},
    {"then yield_self", 1, 0, 0, "mrbbc_then", "rrb", 0, 'b'},
    // (a break takes loop's value, any other pending exit passes through)
    {"loop", 1, 0, 0, "mrbbc_loop", "rb", 0, 'b'},
    {"match", 0, 2, 2, "mrbbc_regex_send_at", "rr12c", kRxMatch, 'u'},
    {"match?", 0, 2, 2, "mrbbc_regex_send_at", "rr12c", kRxMatchP, 'u'},
    // the iterations of a block (mrbbc_iter, by its code)
    {"map collect", 1, 0, 0, "mrbbc_iter", "rrbc", 0, 'b'},
    {"find", 1, 0, 0, "mrbbc_iter", "rrbc", 1, 'b'},
    {"each", 1, 0, 0, "mrbbc_iter", "rrbc", 2, 'b'},
    {"reject", 1, 0, 0, "mrbbc_iter", "rrbc", 3, 'b'},
    {"map! collect!", 1, 0, 0, "mrbbc_iter", "rrbc", 4, 'b'},
    {"filter", 1, 0, 0, "mrbbc_iter", "rrbc", 5, 'b'},
    {"flat_map", 1, 0, 0, "mrbbc_iter", "rrbc", 6, 'b'},
    {"filter_map", 1, 0, 0, "mrbbc_iter", "rrbc", 7, 'b'},
    {"each_byte", 1, 0, 0, "mrbbc_iter", "rrbc", 8, 'b'},
    {"each_char", 1, 0, 0, "mrbbc_iter", "rrbc", 10, 'b'},
    {"select", 1, 0, 0, "mrbbc_iter", "rrbc", 11, 'b'},
    {"any?", 1, 0, 0, "mrbbc_iter", "rrbc", 12, 'b'},
    {"group_by", 1, 0, 0, "mrbbc_iter", "rrbc", 13, 'b'},
    {"transform_values", 1, 0, 0, "mrbbc_iter", "rrbc", 14, 'b'},
    {"to_h", 1, 0, 0, "mrbbc_iter", "rrbc", 15, 'b'},
    {"all?", 1, 0, 0, "mrbbc_iter", "rrbc", 16, 'b'},
    {"take_while", 1, 0, 0, "mrbbc_iter", "rrbc", 17, 'b'},
    {"each_key", 1, 0, 0, "mrbbc_iter", "rrbc", 18, 'b'},
    {"each_value", 1, 0, 0, "mrbbc_iter", "rrbc", 19, 'b'},
    {"each_index", 1, 0, 0, "mrbbc_iter", "rrbc", 20, 'b'},
    {"reject!", 1, 0, 0, "mrbbc_iter", "rrbc", 21, 'b'},
    {"transform_values!", 1, 0, 0, "mrbbc_iter", "rrbc", 22, 'b'},
    {"detect", 1, 0, 0, "mrbbc_iter", "rrbc", 23, 'b'},
    {"find_all", 1, 0, 0, "mrbbc_iter", "rrbc", 24, 'b'},
    {"transform_keys", 1, 0, 0, "mrbbc_iter", "rrbc", 25, 'b'},
    {"drop_while", 1, 0, 0, "mrbbc_iter", "rrbc", 26, 'b'},
    {"slice_when", 1, 0, 0, "mrbbc_iter", "rrbc", 27, 'b'},
    {"chunk", 1, 0, 0, "mrbbc_iter", "rrbc", 28, 'b'},
    // each_with_object passes its argument with each element; find and detect call theirs when none matched (mrbbc_iter2)
    {"each_with_object", 1, 1, 1, "mrbbc_iter2", "rrb1c", 9, 'b'},
    {"find detect", 1, 1, 1, "mrbbc_iter2", "rrb1c", 1, 'b'},
    {"reverse_each", 1, 0, 0, "mrbbc_reverse_each", "rrb", 0, 'b'},
    {"stat", 0, 1, 1, "mrbbc_gc_stat", "rr1", 0, 'u'},
    {"key?", 0, 1, 1, "mrbbc_hash_has_key", "rr1", 0, ' '},
    // (the values' == may run the program)
    {"value? has_value?", 0, 1, 1, "mrbbc_hash_has_value", "rr1", 0, 'u'},
    // to_h of an Array of [key, value] pairs, or of a Hash
    {"to_h", 0, 0, 0, "mrbbc_ary_to_h", "rr", 0, ' '},
    {"find_index", 1, 0, 0, "mrbbc_find_index_blk", "rrb", 0, 'b'},
    {"concat", 0, 1, 1, "mrbbc_concat", "rr1", 0, ' '},
    {"times", 1, 0, 0, "mrbbc_int_times", "rrb", 0, 'b'},
    {"upto", 1, 1, 1, "mrbbc_int_step", "rr1bc", 1, 'b'},
    {"downto", 1, 1, 1, "mrbbc_int_step", "rr1bc", 0, 'b'},
    {"fetch", 1, 1, 1, "mrbbc_hash_fetch_blk", "rr1b", 0, 'b'},
    // the Enumerators of the iterations whose value the block's values make, and of a Hash's and an Integer's
    {"map collect select filter find_all reject filter_map flat_map collect_concat partition group_by sort_by min_by max_by find "
     "detect each_pair each_key each_value each_entry each_index each_byte select! filter! keep_if reject! delete_if sort_by! "
     "find_index index transform_values", 0, 0, 0, "mrbbc_blockless", "rvns", 0, ' ', "bl"},
    {"upto downto", 0, 1, 1, "mrbbc_blockless", "rvns", 0, ' ', "bl"},
    {"min", 0, 1, 1, "mrbbc_minmax_n", "rr1c", 0, 'u'},
    {"max", 0, 1, 1, "mrbbc_minmax_n", "rr1c", 1, 'u'},
    {"sum", 2, 1, 1, "mrbbc_sum_init", "rr1B", 0, 'u', "sum"},
    {"itself regexp default default_proc compare_by_identity? next_float prev_float subclasses attached_object", 0, 0, 0, "mrbbc_core_named", "rrs", 0, ' '},
    {"__autoload_note", 0, 2, 2, "mrbbc_autoload_note", "rr12", 0, ' '},
    {"__autoload_path", 0, 1, 1, "mrbbc_autoload_path", "rr1", 0, ' '},
    {"__freeze_constants", 0, 0, 0, "mrbbc_freeze_constants", "rr", 0, ' '},
    {"__end_boot", 0, 0, 0, "mrbbc_end_boot", "rr", 0, ' '},
    // each_char, each_line and times without a block: the Array an Enumerator of them would give
    {"each_char", 0, 0, 0, "mrbbc_str_chars", "rr", 0, ' '},
    {"each_line", 0, 0, 0, "mrbbc_str_lines", "rr", 0, ' '},
    {"times", 0, 0, 0, "mrbbc_int_times_ary", "rr", 0, ' '},
    {"between?", 0, 2, 2, "mrbbc_between", "rr12", 0, ' '},
    {"merge", 0, 1, 1, "mrbbc_hash_merge", "rr1", 0, ' '},
    {"merge!", 0, 1, 1, "mrbbc_hash_merge_bang", "rr1", 0, ' '},
    {"update", 0, 1, 1, "mrbbc_hash_update", "rr1", 0, ' '},
    {"merge", 1, 1, 1, "mrbbc_hash_merge_blk", "rr1bc", 0, 'u'},
    {"merge! update", 1, 1, 1, "mrbbc_hash_merge_blk", "rr1bc", 1, 'u'},
    // Math's functions (mrbbc_math1 and mrbbc_math2 check the receiver is Math)
    {"atan2 hypot", 0, 2, 2, "mrbbc_math2", "rrs12", 0, ' '},
    {"sqrt cbrt exp log log2 log10 sin cos tan asin acos atan sinh cosh tanh asinh acosh atanh erf erfc gamma lgamma frexp log1p "
     "expm1", 0, 1, 1, "mrbbc_math1", "rrs1", 0, ' '},
    // class_eval, module_eval and instance_eval of a String (the source is the first argument): a closed world has no eval,
    // so the call raises NotImplementedError when it runs
    {"class_eval module_eval instance_eval", 0, 1, 3, "mrbbc_eval_string", "rrs1", 0, 'u'},
    // Array#[]=(start, length, value), insert(index, value) and Hash#key(value): also the fallback of a program's own
    {"[]=", 0, 3, 3, "mrbbc_ary_splice", "rr123", 0, ' '},
    {"insert", 0, 2, 2, "mrbbc_ary_insert", "rr12", 0, ' '},
    {"key", 0, 1, 1, "mrbbc_hash_key_of", "rr1", 0, ' '},
    {"divmod", 0, 1, 1, "mrbbc_divmod", "rr1", 0, ' '},
    {"finite?", 0, 0, 0, "mrbbc_flt_pred", "rrc", 0, ' '},
    {"nan?", 0, 0, 0, "mrbbc_flt_pred", "rrc", 1, ' '},
    {"infinite?", 0, 0, 0, "mrbbc_flt_pred", "rrc", 2, ' '},
    {"floor", 0, 0, 0, "mrbbc_floor", "rr", 0, ' '},
    {"floor", 0, 1, 1, "mrbbc_floor_digits", "rr1c", 0, ' '},
    {"ceil", 0, 1, 1, "mrbbc_floor_digits", "rr1c", 1, ' '},
    {"to_s", 0, 1, 1, "mrbbc_int_to_s_base", "rr1", 0, ' '},
    {"first", 0, 1, 1, "mrbbc_ary_first", "rr1", 0, ' '},
    {"last", 0, 1, 1, "mrbbc_ary_last", "rr1", 0, ' '},
    {"pack", 0, 1, 1, "mrbbc_pack", "rr1", 0, ' '},
    {"unpack", 0, 1, 1, "mrbbc_unpack", "rr1", 0, ' '},
    {"unpack1", 0, 1, 1, "mrbbc_unpack1", "rr1", 0, ' '},
    // PACKED_STRUCT: the bytes of a Struct.packed instance's members, and an instance of the class made from a String's bytes
    {"to_bytes", 0, 0, 0, "mrbbc_packed_bytes", "rr", 0, ' '},
    {"from_bytes", 0, 1, 2, "mrbbc_packed_from", "rvC", 0, ' ', "pk"},
    // a view over a frozen String's bytes, and an array of records in one buffer
    {"view", 0, 1, 2, "mrbbc_packed_view", "rvC", 0, ' ', "pk"},
    {"array", 0, 1, 1, "mrbbc_packed_array", "rr1", 0, ' '},
    // the array in memory that forked processes share, and what they do to a record's member in one step
    {"shared", 0, 1, 1, "mrbbc_packed_shared", "rr1", 0, ' '},
    {"atomic_get", 0, 1, 1, "mrbbc_packed_atomic_get", "rr1", 0, ' '},
    {"atomic_set", 0, 2, 2, "mrbbc_packed_atomic_set", "rr12", 0, ' '},
    {"fetch_add", 0, 2, 2, "mrbbc_packed_fetch_add", "rr12", 0, ' '},
    {"compare_and_set", 0, 3, 3, "mrbbc_packed_compare_and_set", "rr123", 0, ' '},
    {"array_from", 0, 1, 3, "mrbbc_packed_array_from", "rvC", 0, ' ', "pk"},
    // call (and .()) of a block or lambda value, a splat of arguments too; a program's own call is dispatched before
    {"call", 1, 0, 15, "mrbbc_blk_call_blk", "rvCb", 0, 'b', "b"},
    {"call", 0, 0, 15, "mrbbc_blk_call", "rvC", 0, ' ', "b"},
    {"any?", 0, 0, 0, "mrbbc_any", "rr", 0, ' '},
    {"delete", 1, 1, 1, "mrbbc_hash_delete_blk", "rr1b", 0, 'u'},
    {"rindex", 1, 0, 0, "mrbbc_ary_rindex_blk", "rrb", 0, 'b'},
    {"index", 1, 0, 0, "mrbbc_ary_index_blk", "rrb", 0, 'u'},
    {"sort_by", 1, 0, 0, "mrbbc_ary_sort_by_blk", "rrb", 0, 'u'},
    // new with a block and no argument: the class is told at run time
    {"new", 1, 0, 0, "mrbbc_new_blk", "rrb", 0, 'b'},
    // (a Fiber's switch runs the program on another stack and comes back: no pending return or break crosses it)
    {"resume", 0, 0, 14, "mrbbc_fiber_resume", "rvC", 0, ' ', "f"},
    {"transfer", 0, 0, 14, "mrbbc_fiber_transfer", "rvC", 0, ' ', "f"},
    {"yield", 0, 0, 14, "mrbbc_fiber_yield", "rvC", 0, ' ', "f"},
    {"alive?", 0, 0, 0, "mrbbc_fiber_alive", "rr", 0, ' '},
    // ThreadRactor.value_of(r) waits for its thread, which runs the program beside this one: nothing of it crosses to this
    // frame. (r.value is not a row: `value` is a name programs give their own accessors, and a row would take those sends. It is
    // the last resort of that name, below.)
    {"value_of", 0, 1, 1, "mrbbc_ractor_value_of", "rr1", 0, ' '},
    {"make_shareable", 0, 1, 1, "mrbbc_ractor_make_shareable", "rr1", 0, ' '},
    {"shareable?", 0, 1, 1, "mrbbc_ractor_shareable", "rr1", 0, ' '},
    // File.open: without a block no program code runs (the IO is the value, or the runtime raises)
    {"open", 2, 1, 3, "mrbbc_file_open", "rr1nB", 0, 'B', "fo"},
    {"trap", 2, 1, 2, "mrbbc_signal_send", "rvCBs", 0, 'B', "sig"},
    {"list", 0, 0, 0, "mrbbc_signal_send", "rvCBs", 0, ' ', "sig"},
    {"signame", 0, 1, 1, "mrbbc_signal_send", "rvCBs", 0, ' ', "sig"},
    // the instance variable named by the first argument (a get and a defined? pass it twice, a set its value)
    {"instance_variable_get", 0, 1, 1, "mrbbc_ivar_dyn", "rr11c", kIvarGet, ' '},
    {"instance_variable_set", 0, 2, 2, "mrbbc_ivar_dyn", "rr12c", kIvarSet, ' '},
    {"instance_variable_defined?", 0, 1, 1, "mrbbc_ivar_dyn", "rr11c", kIvarDefined, ' '},
    {"const_get", 0, 1, 1, "mrbbc_const_get", "rr1", 0, ' '},
    {"const_get", 0, 2, 2, "mrbbc_const_get2", "rr12", 0, ' '},
    {"round", 0, 0, 1, "mrbbc_round", "rrno", 0, ' '},
};

const SendRow *send_row(const std::string &name, unsigned n, bool has_blk) {
  for (const SendRow &r : kSendRows) {
    if (n < r.lo || n > r.hi || (r.blk != 2 && (r.blk == 1) != has_blk)) continue;
    for (const char *p = r.names; *p != '\0'; p += std::strspn(p, " ")) {
      const std::size_t len = std::strcspn(p, " ");
      if (name.size() == len && name.compare(0, len, p, len) == 0) return &r;
      p += len;
    }
  }
  return nullptr;
}

// Whether a row has the name, of any count of arguments and with or without a block: a send of it that finds no method of
// the program's may be the row's builtin (a class's from_bytes beside a `def self.from_bytes` of another class).
bool send_row_name(const std::string &name) {
  for (const SendRow &r : kSendRows) {
    for (const char *p = r.names; *p != '\0'; p += std::strspn(p, " ")) {
      const std::size_t len = std::strcspn(p, " ");
      if (name.size() == len && name.compare(0, len, p, len) == 0) return true;
      p += len;
    }
  }
  return false;
}

// The Hash of the k keyword pairs at R[first] and after (a key and its value each), built in the frame slot NAME: its address.
std::string emit_kw_hash(Ctx &c, const std::string &name, unsigned first, unsigned k) {
  const std::string h = "$\"" + name + "\"";
  c.add_slot(name, kV());
  if (k == 0) {
    c.line("(eval (call void &\"mrbbc_hash_new\" " + h + " (const long 0)))");
  } else {
    c.reg(first + 2 * k - 1);  // (checks the last register is in the frame)
    c.line("(eval (call void &\"mrbbc_hash_lit\" " + h + " " + h + " " + c.reg(first) + " (const long " + num(k) + ")))");
  }
  return h;
}

// The arguments of a SendCall, in order: r the receiver's register R[a] (the result's too), 1 to 3 the argument's R[a+i],
// o the first argument and p the second, or R[a] when the call has none (not read then), b the block, B the block or nil,
// n the argument count and N one more (the receiver's too), s the method's name, c the code, v the argument vector (the
// receiver first; V with the keywords), C its count and K its keyword flag, x and y the two registers after the arguments (a
// keyword pair; X the first, or R[a] without keywords), q the keyword count.
void emit_send_call(Ctx &c, Shared &sh, const SendSite &s, const SendCall &call) {
  const std::string args = call.args, slot = call.slot;
  CallArgs ca;
  if (args.find_first_of("vV") != std::string::npos) {
    ca = emit_call_args(c, slot + "argv" + s.pc, c.reg(s.a), s.a, s.n, args.find('V') != std::string::npos ? s.k : 0);
  }
  std::string blk;
  if (args.find('B') != std::string::npos) blk = s.has_blk ? c.reg(s.blk_reg) : nil_block(c, slot + "nil" + s.pc);
  std::string text;
  for (const char ch : args) {
    if (!text.empty()) text += ' ';
    switch (ch) {
      case 'r': text += c.reg(s.a); break;
      case 'o': text += c.reg(s.n != 0 ? s.a + 1 : s.a); break;
      case 'p': text += c.reg(s.n == 2 ? s.a + 2 : s.a); break;
      case 'b': text += c.reg(s.blk_reg); break;
      case 'B': text += blk; break;
      case 'n': text += "(const long " + num(s.n) + ")"; break;
      case 'w': text += respond_count(s.n); break;
      case 'N': text += "(const long " + num(s.n + 1) + ")"; break;
      case 's': text += "@\"" + symbol_data(sh, s.name) + "\""; break;
      case 'c': text += "(const int " + num(call.code) + ")"; break;
      case 'v':
      case 'V': text += ca.argv; break;
      case 'C': text += ca.argc; break;
      case 'K': text += ca.kw; break;
      case 'x': text += c.reg(s.a + s.n + 1); break;
      case 'y': text += c.reg(s.a + s.n + 2); break;
      case 'X': text += c.reg(s.k != 0 ? s.a + s.n + 1 : s.a); break;
      case 'q': text += "(const long " + num(s.k) + ")"; break;
      default: text += c.reg(s.a + static_cast<unsigned>(ch - '0')); break;
    }
  }
  if (call.after == 'k') {
    emit_call_checked(c, call.fn, text);
    return;
  }
  c.line("(eval (call void &\"" + std::string(call.fn) + "\" " + text + "))");
  const bool site = call.after == 'b' || ((call.after == 'B' || call.after == 'U') && s.has_blk);
  if (site) emit_block_site(c, c.reg(s.a), s.next_pc);
  else if (call.after == 'u' || call.after == 'U') emit_unwind_check(c);
}

// The core methods without keywords whose last argument is any value: the keywords of a call are that argument, a Hash of them
// (each_with_object(all: All) { }), when no program method answers it.
bool hash_argument_method(const std::string &name) {
  static const std::set<std::string> names = {
      "each_with_object", "with_object", "inject", "reduce", "unshift", "prepend", "insert", "include?", "member?", "index", "find_index",
      "rindex", "count", "delete", "fetch", "fill", "store", "key", "value?", "has_value?", "eql?", "equal?", "replace", "instance_variable_set"};
  return names.count(name) != 0;
}

// CORE_FIRST: whether a send of name with an explicit receiver may run the builtin with no lookup when the receiver is an
// Array, a String, a Hash or a closure. The program defines the name (else there is no lookup to skip), and a lookup from
// such a value could find none of those definitions: its chain is the core class, a program subclass of one, the core
// modules, Object, Kernel and BasicObject, plus what the program mixes in. So every definition must be an instance method
// of a class the program defines whose own chain is known and has no core class but Object (not a subclass of Array, not a
// reopened String), or of a module while the program never calls include. direct_static_prepare's proof rules out
// prepend, extend, refinements, eval and method removal, and no alias, run-time definition, native or other object's
// singleton method may answer the name. A top-level def is Object's and reaches every value, so it refuses. A member of
// a Struct.new class is its instances' alone, and a `def self.name` of a class body is the class's.
// A native of the name refuses too, except with --no-core-natives (the runtime checks it: mrbbc_core_first_name).
// core_first_kinds' names are builtins whose lowering with these counts is the common path (no refusal that the lookup would
// avoid), each with the kinds of value that have it (0: a small Integer).
std::vector<int> core_first_kinds(const std::string &name, unsigned n) {
  if (n == 0 && (name == "size" || name == "length" || name == "empty?")) return {kGcAry, kGcStr, kGcHash};
  if (n == 0 && (name == "first" || name == "last")) return {kGcAry};
  if (n == 0 && name == "clear") return {kGcAry, kGcHash, kGcStr};
  if (n == 1 && name == "include?") return {kGcAry, kGcStr, kGcHash};
  if (n == 1 && name == "key?") return {kGcHash};
  if ((n == 1 && name == "getbyte") || (n == 2 && name == "setbyte") || (n == 0 && name == "bytesize")) return {kGcStr};
  if (n == 1 && name == "<<") return {0, kGcStr, kGcAry};
  if (n >= 1 && name == "push") return {kGcAry};
  if (name == "call") return {kGcClo};
  return {};
}
bool native_owners_core_free(const Shared &sh, bool exact) {
  if (sh.native_owners.empty()) return false;
  if (!exact && (g_chain_unknown_global || g_subclass_unknown)) return false;
  for (const std::string &owner : sh.native_owners) {
    if (owner == "Object" || owner == "BasicObject" || owner == "Kernel" || kCoreSuper.count(owner) != 0) return false;
  }
  if (!exact) {
    for (const auto &[cls, chain] : g_class_chain) {
      if (sh.native_owners.count(last_name_segment(cls)) == 0) continue;
      for (const std::string &up : chain) {
        if (up != "Object" && up != "BasicObject" && kCoreSuper.count(up) != 0) return false;
      }
    }
  }
  return true;
}
bool core_program_free(const Shared &sh, const std::string &name, bool native, bool exact = false, const char *site = nullptr,
                       bool native_free = false, bool skip_mixins = false, bool readers_ok = false);
bool core_first_send(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (!g_core_first || !g_direct_static_sends || g_module_mode || !word_layout() || g_value_bytes != g_pointer_bytes) return false;
  if (k != 0 || n == 15 || has_blk) return false;
  if (core_first_kinds(name, n).empty() || sh.top.count(name) != 0) return false;
  const bool native = sh.native_names.count(name) != 0;
  const bool native_free = native && native_owners_core_free(sh, false);
  if (native ? (!native_free && (!g_no_core_natives || g_no_sym_names)) : sh.defined.count(name) == 0) return false;
  return core_program_free(sh, name, native && !native_free, false, nullptr, native_free);
}
// Whether no method of the program answers name on a value of a core class (and with native, no native does: the runtime
// refuses one of the name on a core class, g_core_first_natives). exact: on a value of the core class itself, which a class
// of the program is never above; else also on an instance of a subclass, which has the core class's kind byte.
// site ("Array" or "Hash"): on one the flow follows (ARRAY_ELEMS), which no `def value.name` was given: the receiver of one is
// lost.
// readers_ok (the type flow's question, arrs_core_name): the readers made at run time are those of classes of the program's
// (g_flow.dyn_classes), which a value of the core class itself is no instance of. (A send lowered as the builtin with no
// lookup does not ask so: the runtime refuses a run-time accessor of such a name, Shared::shadow.)
bool core_program_free(const Shared &sh, const std::string &name, bool native, bool exact, const char *site, bool native_free,
                       bool skip_mixins, bool readers_ok) {
  const bool readers = (sh.dyn_reader >= 0 || sh.dyn_writer >= 0) && !(readers_ok && exact && !g_flow.dyn_classes.empty());
  if (sh.direct_disabled || sh.dm_id >= 0 || readers || g_chain_unknown_global) return false;
  if (g_redef.enum_names.count(name) != 0) return false;  // CORE_REDEF_LOWER: a Hash or a Range runs the program's
  // site: what is above the class, and so may give its value a method: Object, Kernel, BasicObject and the modules any of
  // them includes or prepends
  std::set<std::string> above;
  bool above_known = true;
  if (site) {
    std::vector<std::string> todo = {site, "Object", "Kernel", "BasicObject"};
    while (!todo.empty()) {
      const std::string at = todo.back();
      todo.pop_back();
      if (!above.insert(at).second) continue;
      above_known = above_known && g_chain_unknown.count(at) == 0;
      for (const auto *lists : {&g_includes, &g_prepends}) {
        if (const auto it = lists->find(at); it != lists->end()) todo.insert(todo.end(), it->second.begin(), it->second.end());
      }
    }
    if (!above_known) return false;
    // (an alias in any other class or module makes no method of an Array's)
    if (const auto al = g_arrs.alias_scopes.find(name); al != g_arrs.alias_scopes.end()) {
      for (const std::string &scope : al->second) {
        if (scope == "*" || above.count(scope) != 0) return false;
      }
    }
  } else {
    if (sh.direct_no_bind.count(name) != 0 || g_binding.foreign_singletons.count(name) != 0) return false;
    for (const auto &al : sh.aliases) {
      if (al.first == name || al.second == name) return false;
    }
  }
  const auto named = sh.methods_named.find(name);
  const std::vector<int> bodies = named == sh.methods_named.end() ? std::vector<int>() : named->second;
  if (bodies.empty() && (!native || sh.defined.count(name) != 0) && !native_free) return false;
  for (const int m : bodies) {
    if (sh.accessors.count(m) != 0) {
      if (sh.acc_owners.count(m) == 0) {
        // a member of a Struct.new class: its instances are program objects, never a core value
        bool member = false;
        for (const auto &site : sh.struct_sites)
          for (const auto &mem : site.second) member = member || std::get<1>(mem) == m || std::get<2>(mem) == m;
        if (!member) return false;
        continue;
      }
    } else if (m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() &&
               sh.singleton_bodies.count(sh.methods[static_cast<std::size_t>(m)]) != 0) {
      continue;  // (a class's or module's own: foreign_singletons has any other object's)
    } else if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[static_cast<std::size_t>(m)] == nullptr) {
      return false;
    } else if (sh.instance_defs.count(sh.methods[static_cast<std::size_t>(m)]) == 0) {
      // (some object's own method: of an Array the flow follows only if it was the receiver of the def, which loses it)
      if (site) continue;
      return false;
    }
    std::string home = method_home_raw(sh, m);
    for (char &ch : home) {
      if (ch == '|') ch = ':';
    }
    // (the runtime's Enumerable is for the program's objects: an Array, a Hash or a Range takes its builtin, also when the
    // program has a module Enumerable with the name. An Array has no Comparable.)
    if ((site || skip_mixins) && (home == "Enumerable" || home == "Comparable")) continue;
    if (home.empty() || home == "?" || kCoreSuper.count(home) != 0 || home == "Kernel" || home == "Comparable" ||
        home == "Enumerable")
      return false;
    bool module = false;
    for (const mrb::Irep *mb : sh.module_bodies) module = module || body_cref(sh, mb) == home;
    if (module) {
      if (site) {
        if (above.count(home) != 0) return false;
        continue;
      }
      if (sh.include_calls) return false;
      continue;
    }
    if (exact) continue;
    std::vector<std::string> chain;
    if (!class_chain(sh, home, chain)) return false;
    for (const std::string &scope : chain) {
      if (scope != "Object" && scope != "BasicObject" && kCoreSuper.count(scope) != 0) return false;
    }
  }
  if (native) g_core_first_natives.insert(name);
  return true;
}

// The class word of the value at addr (mrbbc_obj_cls_word), read in place where a word is a pointer and size is not the goal
std::string obj_cls_word(Ctx &c, const std::string &addr) {
  const std::string word = c.fresh();
  if (!word_layout() || g_value_bytes != g_pointer_bytes || g_shared_dispatch) {
    c.line("(let " + word + " long (call long &\"mrbbc_obj_cls_word\" " + addr + "))");
    return word;
  }
  const std::string wt = wty(), w = load_word(c, addr), m = c.fresh(), al = c.fresh(), nz = c.fresh(), pp = c.fresh(), p = c.fresh(),
                    kp = c.fresh(), k = c.fresh(), is = c.fresh(), cp = c.fresh(), cls = c.fresh();
  c.line("(let " + word + " long (const long -1))");
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 0))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcObj) + ")))");
  c.line("(if " + is + " (then");
  c.line("(let " + cp + " (ptr long) (offset " + p + " 0))");
  c.line("(let " + cls + " long (load long " + cp + "))");
  c.line("(set " + word + " " + cls + ")");
  c.line("))))))");
  return word;
}

// The accessor m on the receiver argv[0], whose class a guard has found to be one of classes: IVAR_DIRECT's read or write of
// the variable's slot when it is the same one in each of their layouts (a class whose layout was refused at run time has no
// family number), else the site's cache. No lookup ran, so there is no alias's owner to take.
void emit_accessor_guarded(Ctx &c, Shared &sh, int m, const std::vector<std::string> &classes, const std::string &ret,
                           const std::string &argv, bool give) {
  const auto &acc = sh.accessors.at(m);
  if (g_no_ic) {
    const long fslot = ivar_flat_slot_classes(sh, classes, acc.first);
    if (fslot >= 0) {
      const std::string j = "(const int " + std::to_string(fslot) + ")";
      if (acc.second) {
        c.line("(eval (call void &\"mrbbc_method_frame\" (const long 0)))");
        const std::string v = c.fresh();
        c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
        c.line("(eval (call void &\"mrbbc_setiv_f\" " + argv + " " + v + " " + j + "))");
        c.line("(copy " + vsize() + " " + ret + " " + v + ")");
        return;
      }
      c.line("(eval (call void &\"mrbbc_getiv_f\" " + ret + " " + argv + " " + j + "))");
      return;
    }
  }
  long j = ivar_direct_on() && !g_shared_dispatch ? 0 : -1;
  for (std::size_t i = 0; i < classes.size() && j >= 0; ++i) {
    if (g_ivar_fam.count(classes[i]) == 0) {
      j = -1;
      break;
    }
    const std::vector<std::string> &lay = g_ivar_layout.at(classes[i]);
    const auto at = std::find(lay.begin(), lay.end(), acc.first);
    const long k = at == lay.end() ? -1 : static_cast<long>(at - lay.begin());
    j = i == 0 || k == j ? k : -1;
  }
  if (j < 0) {
    emit_accessor_inline(c, sh, m, ret, argv, give);
    return;
  }
  const std::string pp = c.fresh(), o = c.fresh(), cp = c.fresh(), cl = c.fresh(), fp = c.fresh(), fam = c.fresh(), known = c.fresh(),
                    np = c.fresh(), ns = c.fresh(), has = c.fresh(), ok = c.fresh();
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + argv + " 0))");
  c.line("(let " + o + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + cp + " (ptr (ptr unsigned_char)) (offset " + o + " 0))");
  c.line("(let " + cl + " (ptr unsigned_char) (load (ptr unsigned_char) " + cp + "))");
  c.line("(let " + fp + " (ptr int) (offset " + cl + " " + num(kClsFam) + "))");
  c.line("(let " + fam + " int (load int " + fp + "))");
  c.line("(let " + known + " bool (ne int " + fam + " (const int 0)))");
  c.line("(let " + np + " (ptr unsigned_char) (offset " + o + " " + num(kObjNslot) + "))");
  c.line("(let " + ns + " unsigned_char (load unsigned_char " + np + "))");
  c.line("(let " + has + " bool (lt.u unsigned_char (const unsigned_char " + num(j) + ") " + ns + "))");
  c.line("(let " + ok + " bool (const bool 0))");
  c.line("(if " + known + " (then (if " + has + " (then (set " + ok + " (const bool 1))))))");
  const std::string sym = sym_ns_arg(sh, acc.first), ic = accessor_ic(sh, m);
  if (acc.second) {
    const std::string v = c.fresh();
    c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
    emit_setiv_direct(c, ok, argv, j, v,
                      "(eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") + "\" " + argv + " " + sym + " " + v + " " + ic + "))");
    c.line("(copy " + vsize() + " " + ret + " " + v + ")");
    return;
  }
  give = give && flt_inline();
  emit_getiv_direct(c, ok, argv, j, ret,
                    "(eval (call void &\"" + sym_ns_fn(give ? "mrbbc_getiv_ic_give" : "mrbbc_getiv_ic") + "\" " + ret + " " +
                        argv + " " + sym + " " + ic + "))",
                    give);
}

// the keyword_init: of the Struct.new just made in R[a]
void emit_struct_kwinit(Ctx &c, const Shared &sh, unsigned a) {
  const auto kw = sh.struct_kwinit.find({&c.irep, c.pc});
  if (kw != sh.struct_kwinit.end()) c.line("(eval (call void &\"mrbbc_struct_kwinit\" " + c.reg(a) + " (const int " + num(kw->second) + ")))");
}

void call_facts_send_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts);
// Whether a send of name to a value the facts prove of a core class itself is the builtin's alone: a builtin's name that the
// program or a native defines too (else the send is the builtin's as it is), on no core class
// site: 1 for an Array, 2 for a Hash every use of which the flow follows (ARRAY_ELEMS): no method was defined on the value
// itself, and only what is above its class can answer.
bool exact_core_blk_builtin(const std::string &name, unsigned n) {
  if (const SendRow *row = send_row(name, n, true); row != nullptr) {
    const std::string_view fn(row->call.fn);
    if (fn == "mrbbc_iter" || fn == "mrbbc_iter2" || fn == "mrbbc_reverse_each" || fn == "mrbbc_find_index_blk")
      return true;
  }
  if (n == 0 && (name == "each_with_index" || name == "count" || name == "none?" || name == "delete_if" ||
                 name == "sort" || name == "sort!" || name == "uniq" || name == "uniq!" || name == "partition" ||
                 name == "sort_by!" || name == "each_pair" || name == "sum" || name == "bsearch" ||
                 name == "bsearch_index" || name == "each_line"))
    return true;
  if (n <= 1 && (name == "inject" || name == "reduce" || name == "max_by" || name == "min_by" ||
                 name == "each_cons" || name == "each_slice"))
    return true;
  return false;
}
bool exact_core_send(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk, int site = 0) {
  if (!g_core_first || !g_direct_static_sends || g_module_mode || k != 0 || n == 15) return false;
  if (has_blk && !exact_core_blk_builtin(name, n)) return false;
  if (!mruby_builtin_name(name) || sh.top.count(name) != 0) return false;
  const bool native = sh.native_names.count(name) != 0;
  const bool native_free = native && native_owners_core_free(sh, true);
  if (native ? (!native_free && (!g_no_core_natives || g_no_sym_names)) : sh.defined.count(name) == 0) return false;
  return core_program_free(sh, name, native && !native_free, true, site == 1 ? "Array" : site == 2 ? "Hash" : nullptr, native_free,
                           has_blk);
}
// ATTR_SITE: whether a send may take a reader's slot in place: no argument, an explicit receiver, and a name the program
// has a reader for (attr_reader's or a Struct member's; with a Struct of member names known at run time, any name). The
// test is the cell's alone (the runtime's AttrSite): no rule of the closed world is used, so module mode has it too.
bool attr_site_name(const Shared &sh, const std::string &name) {
  if (sh.dyn_reader >= 0) return true;
  for (const auto &acc : sh.accessors) {
    if (!acc.second.second && acc.second.first.compare(1, std::string::npos, name) == 0) return true;
  }
  return false;
}
bool attr_site_wanted(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk, SendMode mode) {
  return g_attr_site && g_rt_direct && g_value_bytes == 8 && g_pointer_bytes == 8 && !g_compact && !g_no_ic && !g_rc_counts &&
         !g_no_sym_names && !g_strip_symtab && n == 0 && k == 0 && !has_blk && mode == SendMode::kDirect && attr_site_name(sh, name);
}
// ATTR_CLEAR: the site's code does not test the method epoch, as the runtime takes the cell's class away when the epoch
// moves (mrbbc_attr_site_learn_clear); 1 is the class of a cell with none. A worker thread's cells are its own, which the
// thread that moves the epoch cannot reach: --thread-state keeps the test.
bool attr_clear() { return g_attr_clear && !g_thread_state; }
std::string attr_site_cell(Shared &sh) {
  const std::string item = "mrbbc_attrsite" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << item << "\" (array 40 char) 40 8 (static)" << cache_cell_tls() << " (init "
          << (attr_clear() ? "(scalar 0 long (const long 1)) (zero 8 32)" : "(zero 0 40)") << "))\n";
  return "@\"" + item + "\"";
}
// ATTR_SITE's read: the receiver is an object of the cell's class, in the cell's method epoch, with none of an object's rarer
// parts (singleton methods, extended modules, variables outside its slots) and as many slots as the cell needs: the word of
// the cell's slot is the reader's value, and the code jumps to done. An unset variable goes on to the lookup, and so does
// an unboxed Float, unless the reader is a Float operator's (give), which is given the double (emit_getiv's give).
void emit_attr_site(Ctx &c, const std::string &cell, const std::string &recv, const std::string &done, bool give) {
  const std::string P = "(ptr unsigned_char)";
  int depth = 0;
  auto let = [&](const std::string &type, const std::string &expr) {
    const std::string t = c.fresh();
    c.line("(let " + t + " " + type + " " + expr + ")");
    return t;
  };
  auto when = [&](const std::string &cond) {
    c.line("(if " + cond + " (then");
    ++depth;
  };
  auto cell_word = [&](long off) { return let("long", "(load long " + let("(ptr long)", "(offset " + cell + " " + num(off) + ")") + ")"); };
  const std::string w = load_word(c, recv);
  const std::string low = let("long", "(and long " + w + " (const long 7))");
  when(let("bool", "(eq long " + low + " (const long 0))"));
  when(let("bool", "(lt.u long (const long 8) " + w + ")"));
  const std::string p = let(P, "(i2p " + P + " " + w + ")");
  const std::string kind = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " -" + num(kKindBeforeObject) + ")") + ")");
  when(let("bool", "(eq unsigned_char " + kind + " (const unsigned_char " + num(kGcObj) + "))"));
  const std::string cls = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 0)") + ")");
  when(let("bool", "(eq long " + cls + " " + cell_word(0) + ")"));
  if (!attr_clear()) {
    const std::string cur = let("long", "(load long @\"mrbbc_rt_meth_epoch\")");
    when(let("bool", "(eq long " + cur + " " + cell_word(8) + ")"));
  }
  const std::string iv = let("long", "(load long " + let("(ptr long)", "(offset " + p + " " + num(kObjIv) + ")") + ")");
  when(let("bool", "(eq long " + iv + " (const long 0))"));
  const std::string ns = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " " + num(kObjNslot) + ")") + ")");
  const std::string nsl = let("long", "(iconv long " + ns + ")");
  const std::string few = let("bool", "(lt.u long " + nsl + " " + cell_word(24) + ")");
  c.line("(if " + few + " (then) (else");
  ++depth;
  const std::string at = let("long", "(wadd long " + w + " " + cell_word(16) + ")");
  const std::string vp = let("(ptr long)", "(i2p (ptr long) " + at + ")");
  const std::string v = let("long", "(load long " + vp + ")");
  std::string un;
  if (give) {
    const std::string isf = let("bool", "(eq long " + v + " (const long 8))");
    const std::string fat = let("long", "(wadd long " + at + " (const long 8))");
    c.line("(if " + isf + " (then");
    const std::string fd = let("double", "(load double " + let("(ptr double)", "(i2p (ptr double) " + fat + ")") + ")");
    c.line(fret_give_ir(fd) + " (goto " + done + ")))");
    un = let("bool", "(eq long " + v + " (const long 12))");
  } else {
    // (the words 8, an unboxed Float, and 12, unset, are one test: getiv_direct_open's)
    const std::string v8 = let("long", "(wsub long " + v + " (const long 8))");
    const std::string v4 = let("long", "(and long " + v8 + " (const long -5))");
    un = let("bool", "(eq long " + v4 + " (const long 0))");
  }
  c.line("(if " + un + " (then) (else");
  ++depth;
  c.line("(store long " + let("(ptr long)", "(offset " + recv + " 0)") + " " + v + ")");
  c.line("(goto " + done + ")");
  c.line(std::string(static_cast<std::size_t>(depth) * 2, ')'));
}

// ATTR_SITE's learning call after a lookup that hit a reader (args: the receiver, the variable and the method's number).
// A resting site (mrbbc_attr_site_learn: the cell's fifth word past 64) makes no call and counts the word down.
std::string attr_site_learn_ir(Ctx &c, const std::string &args) {
  const std::string np = c.fresh(), nd = c.fresh(), live = c.fresh(), less = c.fresh();
  return "(let " + np + " (ptr long) (offset " + c.attr_cell + " 32)) (let " + nd + " long (load long " + np + ")) (let " + live +
         " bool (le.s long " + nd + " (const long 64))) (if " + live + " (then (eval (call void &\"mrbbc_attr_site_learn" + (attr_clear() ? "_clear" : "") + "\" " +
         c.attr_cell + " " + c.attr_sendic + " " + args + "))) (else (let " + less + " long (wsub long " + nd +
         " (const long 1))) (store long " + np + " " + less + ")))";
}

int core_result_mask(const Shared &sh, const std::string &name, long argc);
void lower_send(Ctx &c, Shared &sh, const mrb::Insn &in, const std::string &name, unsigned a, unsigned n, unsigned k,
                bool has_blk, SendMode mode = SendMode::kDirect, const std::string &sfx = "", bool closed_blk = false) {
  // CORE_RESULTS_CHECK (--check-core-results, a test build): the result of a send with a line in
  // mrbbc_core_results.inc is asserted after it (a runtime built -DMRBBC_CHECK_RESULTS; without, the calls do nothing)
  if (g_check_core_results && c.checked_pc != in.pc && !has_blk && k == 0 && n != 15 && core_result_mask(sh, name, n) != 0) {
    const std::size_t was = std::exchange(c.checked_pc, in.pc);
    const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0;
    const std::string cls = c.fresh(), arg = c.fresh();
    c.line("(let " + cls + " int (call int &\"mrbbc_check_class\" " + c.reg(self_send ? 0 : a) + "))");
    c.line("(let " + arg + " int (call int &\"mrbbc_check_class\" " + c.reg(n == 0 ? 0 : a + 1) + "))");
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx, closed_blk);
    c.line("(eval (call void &\"mrbbc_check_result\" " + c.reg(a) + " " + cls + " " + arg + " " + sym_cstr(sh, name) +
           " (const int " + num(n) + ") (const int " + num(core_result_mask(sh, name, n)) + ")))");
    c.checked_pc = was;
    return;
  }
  // ATTR_SITE: this send's code ends at a label the slot's read jumps to (written where the code has the lookup, below)
  if (c.attr_insn != &in && attr_site_wanted(sh, name, n, k, has_blk, mode)) {
    const mrb::Insn *const was_insn = std::exchange(c.attr_insn, &in);
    const std::string was_done = std::exchange(c.attr_done, done_label(c));
    const bool was_used = std::exchange(c.attr_used, false);
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx, closed_blk);
    if (c.attr_used) c.line("(label " + c.attr_done + ")");
    c.attr_insn = was_insn;
    c.attr_done = was_done;
    c.attr_used = was_used;
    return;
  }
  // PACKED_ELEM: the receiver is still the packed array and the index when the flag is set (emit_packed_elem): the member read
  // from the record, or, where the bytes alone do not do, the view made now, and the send as it is
  if (c.elem_pc == in.pc) {
    c.elem_pc = SIZE_MAX;
    const std::string done = done_label(c);
    c.line("(if " + c.elem_flag + " (then");
    emit_packed_direct(c, sh, c.elem_m, c.reg(a), "", "", c.fret_acc && c.fret_name == name && flt_inline(), done, c.elem_rec);
    if (sh.packed_acc.at(c.elem_m).kind / 2 == 3) c.line("(eval (call void &\"mrbbc_getidx_at\" " + c.reg(a) + "))");  // (a 64-bit one's Bignum)
    c.line("))");
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "e", closed_blk);
    c.line("(label " + done + ")");
    return;
  }
  // PACKED_STRUCT: Struct.packed of literal members and types (packed_names): the Struct class and each member's reader and
  // writer, as Struct.new's, then each member's type (mrbbc_struct_pack), which makes the class's instances keep it as bytes
  if (const auto pk = sh.struct_packed.find({&c.irep, in.pc}); pk != sh.struct_packed.end() && name == "packed") {
    c.line("(eval (call void &\"mrbbc_struct_new\" " + c.reg(a) + " " + c.reg(a) + "))");
    const auto &members = sh.struct_sites.at({&c.irep, in.pc});
    for (std::size_t m = 0; m < members.size(); ++m) {
      // (in this order: EVAL_ORDER)
      const std::string iv = sym_cstr(sh, "@" + std::get<0>(members[m])), set = sym_cstr(sh, std::get<0>(members[m]) + "="),
                        get = sym_cstr(sh, std::get<0>(members[m]));
      c.line("(eval (call void &\"mrbbc_struct_member\" " + c.reg(a) + " " + get + " " + set + " " + iv + " (const long " +
             num(std::get<1>(members[m])) + ") (const long " + num(std::get<2>(members[m])) + ")))");
      c.line("(eval (call void &\"mrbbc_struct_pack\" " + c.reg(a) + " (const int " + num(pk->second[m]) + ")))");
    }
    if (ivar_direct_on()) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr unsigned_char) (offset @\"mrbbc_pkcls\" " +
             std::to_string(sh.packed_index.at({&c.irep, in.pc}) * g_pointer_bytes) + "))");
      c.line("(eval (call void &\"mrbbc_struct_pack_cell\" " + c.reg(a) + " " + p + "))");
    }
    return;
  }
  // (any other call of a `packed` the program does not define: the members and their types must be known here, as the
  // accessors and the layout are made from them)
  if (name == "packed" && sh.defined.count(name) == 0) {
    throw Refused("refused: " + std::string(in.name) + " of method 'packed' takes literal `member: :type` keywords on the constant "
                  "Struct, the types u8 i8 u16 i16 u32 i32 u64 i64 f32 f64 (pc " + std::to_string(in.pc) + ")");
  }
  // NIL_SPLIT: the facts give the receiver as nil or a value of one kind (an instance variable before its first store, a
  // result that may be nil). One test of nil, then the send as the kind alone lowers it; nil takes the send as it was.
  if (c.send_maybe != kTyNone && c.site_facts != nullptr && mode == SendMode::kDirect && !has_blk && k == 0 && n < 15 &&
      (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && in.args.at(0) == a && !g_module_mode && c.vcall == nullptr &&
      !stk_has_site(c) && !esc_has_site(c) && c.spec_name != name && !c.core_first &&
      !c.core_first_rest && !c.no_recv_guard && c.typed_pc != in.pc && c.recv_pc != in.pc && c.new_pc != in.pc &&
      c.exact_arr_pc != in.pc && (c.kind == Kind::Method || c.kind == Kind::Block)) {
    const int kind = c.send_maybe;
    c.send_maybe = kTyNone;
    RegFacts with = *c.site_facts;
    const RegFacts without = with;
    with[a] = kind;
    const auto prepare = [&](const RegFacts &facts) {
      typed_direct_prepare(c, sh, in, facts);
      exact_core_prepare(c, sh, in, facts);
      recv_direct_prepare(c, sh, in, facts);
      if (c.recv_pc == SIZE_MAX && c.new_pc == SIZE_MAX) call_facts_send_prepare(c, sh, in, facts);
    };
    prepare(with);
    std::vector<std::string> classes;
    // (a site that asks a method of the program for an unboxed Float asks in that method's branch only: the builtin's arm
    // leaves its value in the register as the lookup's miss does, so only that arm is taken there)
    const bool fret = c.fret_meth || c.fret_acc;
    const bool core = ty_exact_core(kind) && exact_core_send(sh, name, n, k, has_blk, c.send_site);
    const bool gains = core || (!fret && (c.recv_pc == in.pc || c.typed_pc == in.pc || c.exact_arr_pc == in.pc ||
                                          (!guard_table_mode() && proven_arm(sh, kind, name, n, classes) >= 0)));
    prepare(without);
    if (gains) {
      const std::string nil = is_nil(c, c.reg(a));
      c.line("(if " + nil + " (then");
      c.no_recv_guard = true;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "z", closed_blk);
      c.no_recv_guard = false;
      c.line(") (else");
      prepare(with);
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "y", closed_blk);
      c.line("))");
      prepare(without);
      return;
    }
  }
  const bool core_send = mode == SendMode::kDirect && !has_blk && k == 0 && n != 15 && !g_module_mode &&
                         (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && in.args.at(0) == a && c.vcall == nullptr &&
                         !stk_has_site(c) && !esc_has_site(c) && c.typed_pc != in.pc && c.recv_pc != in.pc &&
                         c.new_pc != in.pc && c.exact_arr_pc != in.pc &&
                         (c.spec_name != name || std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) == 0);
  const bool core_blk_send = mode == SendMode::kDirect && has_blk && k == 0 && n != 15 && !g_module_mode &&
                             in.op == mrb::OP_SENDB && in.args.at(0) == a && c.vcall == nullptr &&
                             !stk_has_site(c) && !esc_has_site(c) && c.typed_pc != in.pc && c.recv_pc != in.pc &&
                             c.new_pc != in.pc && c.exact_arr_pc != in.pc &&
                             (c.spec_name != name || std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) == 0);
  const bool plain_send = core_send && !c.fret_meth && !c.fret_acc;
  // the builtin of a name neither the program nor a native defines, in place: nil? of any value, ~ of a small integer
  // (the word of ~v is minus the word of v)
  if (plain_send && n == 0 && word_layout() && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
      (name == "nil?" || (name == "~" && c.send_fact == kTySmall))) {
    sh.shadow.insert(name);
    const std::string r = c.reg(a);
    if (name == "nil?") {
      const std::string nil = is_nil(c, r);
      c.line("(if " + nil + " (then");
      store_tag(c, r, kTagTrue);
      c.line(") (else");
      store_tag(c, r, kTagFalse);
      c.line("))");
    } else {
      const std::string w = load_word(c, r), v = c.fresh(), p = c.fresh();
      c.line("(let " + v + " " + wty() + " (wsub " + wty() + " " + wconst(0) + " " + w + "))");
      c.line("(let " + p + " (ptr " + wty() + ") (offset " + r + " 0))");
      c.line("(store " + wty() + " " + p + " " + v + ")");
    }
    return;
  }
  // EXACT_CORE_SEND: the facts prove the receiver a value of a core class itself (an Array literal's, a String's, an
  // Integer), which no method of the program answers: the builtin, with no lookup. (A form the builtin's lowering refuses
  // stays the send it was.)
  if ((core_send || core_blk_send) && !c.core_first && !c.core_first_rest && ty_exact_core(c.send_fact) &&
      exact_core_send(sh, name, n, k, has_blk, c.send_site)) {
    const std::streamoff mark = static_cast<std::streamoff>(c.body.tellp());
    const bool guard = c.no_recv_guard;
    bool ok = true;
    c.core_first = c.no_recv_guard = true;
    try {
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "x", closed_blk);
    } catch (const Refused &) {
      ok = false;
    }
    c.core_first = false;
    c.no_recv_guard = guard;
    if (ok) return;
    c.body.cut(static_cast<std::size_t>(mark), false);
  }
  // (not at a send whose arguments another rule keeps out of their registers: a literal Array argument left virtual for
  // the callee, a stack site with arguments, a specialized site that may hold a Float unboxed. A site that asks a program
  // method for an unboxed Float asks in that method's branch only, so the builtin's arm leaves its value in the register as
  // the lookup's miss does.)
  if (!c.core_first && !c.core_first_rest && mode == SendMode::kDirect && c.typed_pc != in.pc && c.recv_pc != in.pc &&
      c.vcall == nullptr && (n == 0 || !stk_has_site(c)) &&
      (c.spec_name != name || std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) == 0) &&
      (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && core_first_send(sh, name, n, k, has_blk)) {
    // the receiver's kind byte: a value of core_first_kinds takes the builtin's arm
    const std::vector<int> kinds = core_first_kinds(name, n);
    const std::string r = c.reg(a), wt = wty(), w = load_word(c, r), done = done_label(c);
    std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), pp = c.fresh(), p = c.fresh(), kp = c.fresh(), kd = c.fresh(), is = c.fresh();
    if (kinds.front() == 0) c.line("(let " + is + " bool " + word_is_int(c, w) + ")");
    else c.line("(let " + is + " bool (const bool 0))");
    c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
    c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
    c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
    c.line("(if " + al + " (then (if " + nz + " (then");
    c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + r + " 0))");
    c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
    c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kKindBeforeObject) + "))");
    c.line("(let " + kd + " unsigned_char (load unsigned_char " + kp + "))");
    for (int kind : kinds) {
      if (kind == 0) continue;
      const std::string e = c.fresh();
      c.line("(let " + e + " bool (eq unsigned_char " + kd + " (const unsigned_char " + num(kind) + ")))");
      c.line("(if " + e + " (then (set " + is + " (const bool 1))))");
    }
    c.line("))))");
    const bool guard = c.no_recv_guard;
    c.line("(if " + is + " (then");
    esc_core_hook(c, name, a, n);
    c.core_first = true;
    c.no_recv_guard = true;
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "c", closed_blk);
    c.core_first = false;
    c.no_recv_guard = guard;
    c.line("(goto " + done + ")");
    c.line("))");
    c.core_first_rest = true;
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "r", closed_blk);
    c.core_first_rest = false;
    c.line("(label " + done + ")");
    return;
  }
  struct ArmsScope {
    Ctx &c;
    std::vector<std::pair<int, std::vector<std::string>>> saved;
    ~ArmsScope() { c.guard_arms = saved; }
  } arms_scope{c, c.guard_arms};
  c.guard_arms.clear();
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                  std::to_string(in.pc) + ")");
  };
  // SPLAT_COUNTS: a builtin's call with a splat that no form below takes (`a.first(*n)`, `s.center(*args)`): the call of each
  // count from none to four, chosen by the Array's length at run time. mrbbc_splat_spread puts the elements in R[a+1] and
  // the registers after it, which are the call's own (the frame keeps kRegSlack past the irep's); a count whose form is
  // refused, or one past four, is mrbbc_send_fail_n's error when it runs: mruby's ArgumentError for a count the builtin's
  // method does not take, else NotImplementedError. False (the refusal stands) when no count has a form or the registers do
  // not reach.
  auto splat_counts = [&]() {
    static int depth = 0;
    const unsigned regs = c.regmap != nullptr ? static_cast<unsigned>(c.regmap->size()) : c.nregs;
    if (depth != 0 || n != 15 || k != 0 || has_blk || g_module_mode || sh.defined.count(name) != 0 || !core_method_name(name) ||
        a + 3 >= regs)
      return false;
    const std::string fail = "(eval (call void &\"mrbbc_send_fail\" " + c.reg(a) + " " + sym_cstr(sh, name) + " (const int 0)))";
    // (with the count: one that the builtin's method does not take is mruby's ArgumentError, CORE_ARITY in the runtime)
    const std::string fail_n = "(eval (call void &\"mrbbc_send_fail_n\" " + c.reg(a) + " " + sym_cstr(sh, name) + " (const int 0) ";
    if (c.vrest_x != 0 && a + 1 == c.vrest_x) {
      // a rest parameter that is not made: R[a+1] is its count. This text does not take it through vrest_call_args, so
      // the call is lowered again with the Array made (vrest_send_ok), and this is dropped
      c.line(fail);
      return true;
    }
    const unsigned most = std::min(4u, regs - (a + 3));
    std::vector<std::string> forms(most + 1);
    std::vector<bool> has(most + 1, false);
    bool any = false;
    IrText saved;
    std::swap(c.body, saved);
    ++depth;
    for (unsigned i = 0; i <= most; ++i) {
      c.body.take();
      try {
        lower_send(c, sh, in, name, a, i, 0, false, mode, sfx + "s" + std::to_string(i), false);
        forms[i] = c.body.take();
        // (a count outside the builtin's arity is its ArgumentError, which is a form, but alone it shows no builtin)
        has[i] = true;
        any = any || forms[i].find("mrbbc_arity_fail") == std::string::npos;
      } catch (const Refused &) {
        has[i] = false;
      }
    }
    --depth;
    std::swap(c.body, saved);
    if (!any) return false;
    const std::string cnt = c.fresh();
    c.line("(let " + cnt + " long (call long &\"mrbbc_splat_spread\" " + c.reg(a + 1) + " (const long " + num(most) + ")))");
    for (unsigned i = 0; i <= most; ++i) {
      const std::string is = c.fresh();
      c.line("(let " + is + " bool (eq long " + cnt + " (const long " + num(i) + ")))");
      c.line("(if " + is + " (then");
      if (has[i]) c.body << forms[i];
      else c.line(fail_n + "(const long " + num(i) + ")))");
      c.line(") (else");
    }
    c.line(fail_n + cnt + "))");
    for (unsigned i = 0; i <= most; ++i) c.line("))");
    emit_unwind_check(c);
    return true;
  };
  if (c.typed_pc == in.pc && mode == SendMode::kDirect && !has_blk) {
    if (c.typed_guard.empty()) {
      emit_typed_direct(c, in, a);
      return;
    }
    // NATIVE_WRAPPER (bc2cpp's codegen_native_direct.rb, owner-resolved from the typed table): an unproven receiver is tested
    // for the row's owner's exact class (the class word its CLASS instruction stored, as RECV_GUARD does), then the direct
    // call; any other receiver takes the dispatch. Off where RECV_GUARD is off, for a class the program does not define, in
    // module mode (no class words), and where another object's singleton or a visibility could answer the name.
    const std::string owner = c.typed_guard;
    c.typed_guard.clear();
    const bool known_owner = g_class_chain.count(owner) != 0;
    const bool native_owner = !known_owner && !owner.empty() && owner != "?" && kCoreSuper.count(owner) == 0 &&
                              owner != "Object" && owner != "BasicObject" && owner != "Kernel";
    const bool guarded = g_recv_guards && (g_recv_guards_all || g_binding.guarded.count(&c.irep) != 0) && !g_module_mode &&
                         (known_owner || native_owner) && g_binding.foreign_singletons.count(name) == 0 &&
                         !g_chain_unknown_global && !direct_visibility_blocked(sh, owner, name);
    if (guarded) {
      if (native_owner) g_binding.native_cells.insert(owner);
      const std::string word = obj_cls_word(c, c.reg(a));
      const std::string p = class_cell(c, owner), w = c.fresh(), eq = c.fresh();
      c.line("(let " + w + " long (load long " + p + "))");
      c.line("(let " + eq + " bool (eq long " + word + " " + w + "))");
      c.line("(if " + eq + " (then");
      emit_typed_direct(c, in, a);
      c.line(") (else");
      c.typed_pc = SIZE_MAX;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "t", closed_blk);
      c.line("))");
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
    c.typed_pc = SIZE_MAX;
  }
  // MODULE_SINGLETON and RECV_GUARD: only the plain explicit-receiver call, at a site with nothing else to set up
  const bool arm_site = mode == SendMode::kDirect && !has_blk && k == 0 && n < 15 && c.vcall == nullptr && !stk_has_site(c) &&
                          // (a specialized site may hold Float arguments unboxed, which only the dispatched branches take)
                          (c.spec_name != name || std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) == 0) &&
                          !c.no_recv_guard && (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) &&
                          (c.kind == Kind::Method || c.kind == Kind::Block || c.kind == Kind::Main);
  // (recv_direct_prepare's bound sends are the direct call below, except an accessor's, which has no slot of its own there)
  const bool guard_site = arm_site && c.recv_pc != in.pc;
  const bool plain_site = guard_site && !c.fret_meth && !c.fret_acc;
  const bool plain_recv = plain_site && !esc_has_site(c);
  if (mode == SendMode::kDirect && !has_blk && k == 0 && name == "freeze" && n == 0 && !g_module_mode &&
      (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) &&
      (c.send_fact == kTyArr || c.send_fact == kTyStr || c.send_fact == kTyHsh) && core_freeze_ok(sh) &&
      sh.direct_no_bind.count("freeze") == 0) {
    c.line("(eval (call void &\"mrbbc_send0\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(kMFreeze) + ")))");
    g_direct_sites.insert({&c.irep, in.pc});
    return;
  }
  const bool singleton_site = mode == SendMode::kDirect && k < 15 && n < 15 && c.vcall == nullptr && !stk_has_site(c) &&
                              (c.spec_name != name || std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) == 0) &&
                              !c.no_recv_guard && (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB) &&
                              (c.kind == Kind::Method || c.kind == Kind::Block || c.kind == Kind::Main) &&
                              c.recv_pc != in.pc && !c.fret_meth && !c.fret_acc && ((!has_blk && k == 0) || !esc_has_site(c));
  if (singleton_site && (ty_is_mod(c.send_fact) || ty_is_cls(c.send_fact))) {
    const bool is_class = ty_is_cls(c.send_fact);
    const std::size_t id = static_cast<std::size_t>(is_class ? (c.send_fact - kTyObj - 1) / 2 : c.send_fact - kTyModBase);
    const bool main_like = c.kind == Kind::Main || (c.kind == Kind::Block && sh.block_method.count(&c.irep) == 0);
    const long arity_n = k == 0 ? static_cast<long>(n) : -1L;
    const int m = singleton_target(sh, g_fact_classes.at(id), name, arity_n, is_class, main_like, has_blk);
    if (m >= 0 && method_takes_kw(sh, m, n, k, has_blk)) {
      if (!has_blk && k == 0) esc_send_hook(c, "", name, a, n, m);
      const CallArgs ca = emit_call_args(c, "sgargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k, !has_blk && k == 0);
      const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "sgnil" + std::to_string(in.pc) + sfx);
      c.line(method_call(sh, m, ca.argv, c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw));
      if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
      else if (!method_cannot_unwind(sh, m)) emit_unwind_check(c);
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
  }
  // MODULE_NATIVE: a native module function on the constant module, whose C entry does the call when its arguments have the
  // types it takes (else it gives 0 and the send dispatches). The program must not give the module a method of the name.
  // (An escape site is one too: its flags are clear before the send, and only a method known to keep nothing sets them.)
  if (plain_site && ty_is_mod(c.send_fact) && g_module_natives != nullptr && !g_module_mode && !g_chain_unknown_global &&
      bindable_name(sh, name, true) && g_binding.foreign_singletons.count(name) == 0) {
    const std::string &owner = g_fact_classes.at(static_cast<std::size_t>(c.send_fact - kTyModBase));
    const ModuleNative *row = nullptr;
    for (const ModuleNative &m : *g_module_natives) {
      if (m.owner == owner && m.method == name && m.arity == static_cast<int>(n)) row = &m;
    }
    if (row != nullptr && g_binding.singletons.count({owner, name}) == 0 && !direct_visibility_blocked(sh, owner, name)) {
      std::string call = "nfcx_modfn_" + row->symbol + "\" " + c.reg(a);
      for (unsigned i = 1; i <= n; ++i) call += " " + c.reg(a + i);
      const std::string ran = c.fresh(), no = c.fresh();
      c.line("(let " + ran + " int (call int &\"" + call + "))");
      c.line("(let " + no + " bool (eq int " + ran + " (const int 0)))");
      c.line("(if " + no + " (then");
      c.no_recv_guard = true;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "m", closed_blk);
      c.no_recv_guard = false;
      c.line(") (else");
      emit_unwind_check(c);
      c.line("))");
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
  }
  // One arm of a guard: the call of the method m on a receiver known to be an exact instance of one of classes
  // (alone: the one arm of a site with no test, which CALL_INLINE may lower as the method's body)
  const auto emit_arm = [&](int m, const std::vector<std::string> &classes, const std::string &id, bool alone = false) {
    if (alone && !has_blk && k == 0 && n != 15 && sh.accessors.count(m) == 0 && emit_inline_call(c, sh, m, name, a, a, n, in)) return;
    esc_send_hook(c, "", name, a, n, m);
    const CallArgs ca = emit_call_args(c, "gargv" + std::to_string(in.pc) + id, c.reg(a), a, n, 0, true);
    if (sh.accessors.count(m) != 0) {
      emit_accessor_guarded(c, sh, m, classes, c.reg(a), ca.argv, c.fret_acc && c.fret_name == name);
      return;
    }
    const std::string blk = nil_block(c, "gnil" + std::to_string(in.pc) + id);
    const std::string args = c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw;
    const std::string ask = c.fret_meth && c.fret_name == name && fret_target(sh, m) ? fret_ask_ir() + " " : std::string();
    const std::string plain = method_call(sh, m, ca.argv, args), spec = spec_call(c, m, name, ca.argc, args, plain);
    const std::string call = sret_ask(c, m, name) + ask + spec;
    // (FAST_ENTRY: the method's fast code first, for the plain call)
    c.line(spec == plain && c.spec_name != name ? fe_wrap(c, m, c.reg(a), ca.argv, ca.argc, ca.kw, call) : call);
    if (!method_cannot_unwind(sh, m)) emit_unwind_check(c);
    fe_place_done(c);
  };
  // PROVEN_ARM: the facts name the receiver's class, so the arm needs no test. In guard_table_mode(), only non-accessor
  // targets are taken (and not inlined) so no class words or accessor-inline changes are needed.
  if (arm_site && (c.recv_pc != in.pc || sh.accessors.count(c.recv_m) != 0)) {
    std::vector<std::string> classes;
    if (const int m = proven_arm(sh, c.send_fact, name, n, classes, c.kind == Kind::Main);
        m >= 0 && (!guard_table_mode() || sh.accessors.count(m) == 0)) {
      emit_arm(m, classes, sfx, !guard_table_mode());
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
    std::string core_cls;
    if (const int m = core_proven_arm(sh, c.send_fact, name, n, core_cls, c.kind == Kind::Main);
        m >= 0 && (!guard_table_mode() || sh.accessors.count(m) == 0)) {
      emit_arm(m, {core_cls}, sfx, !guard_table_mode());
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
  }
  // PACKED_DIRECT: a member of a Struct.packed class: the receiver's class word tested for the class each site made, then the
  // bytes in place. A receiver of another class, or an access the bytes alone do not do, takes the send as it was.
  if (guard_site && c.kind != Kind::Main && !c.packed_tested && c.send_fact == kTyNone && n <= 1 &&
      (g_recv_guards_all || g_binding.guarded.count(&c.irep) != 0)) {
    if (const std::vector<int> arms = packed_guard_arms(sh, name, n); !arms.empty()) {
      const std::string word = obj_cls_word(c, c.reg(a)), done = done_label(c);
      for (const int m : arms) {
        const std::string p = c.fresh(), w = c.fresh(), eq = c.fresh();
        c.line("(let " + p + " (ptr long) (offset @\"mrbbc_pkcls\" " + std::to_string(sh.packed_acc.at(m).site * g_pointer_bytes) + "))");
        c.line("(let " + w + " long (load long " + p + "))");
        c.line("(let " + eq + " bool (eq long " + word + " " + w + "))");
        c.line("(if " + eq + " (then");
        esc_send_hook(c, "", name, a, n, m);
        emit_packed_direct(c, sh, m, c.reg(a), c.reg(a), n == 1 ? c.reg(a + 1) : "", c.fret_acc && c.fret_name == name && flt_inline(), done);
        c.line("))");
      }
      c.packed_tested = true;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "k", closed_blk);
      c.packed_tested = false;
      c.line("(label " + done + ")");
      return;
    }
  }
  // with shared dispatch a guard is data (guard_thunk), so every site takes it; an inline one costs code at each site, which
  // only the listed functions pay
  const bool guard_table = guard_table_mode();
  // (an inline arm knows its method, so it tells the site's escape plan and asks for a Float as the dispatched branches do)
  if ((guard_table ? plain_recv : guard_site) && (c.send_fact == kTyNone || ty_is_inst(c.send_fact) || ty_is_inst_x(c.send_fact)) &&
      (guard_table || g_recv_guards_all || g_binding.guarded.count(&c.irep) != 0)) {
    const auto arms = recv_guard_arms(sh, name, n, c.kind == Kind::Main);
    const auto core_arms = (!guard_table && c.send_fact == kTyNone)
                               ? core_guard_arms(sh, name, n, c.kind == Kind::Main)
                               : std::vector<std::pair<int, std::string>>{};
    if (guard_table) {
      c.guard_arms = arms;
      if (!arms.empty()) g_direct_sites.insert({&c.irep, in.pc});
    } else if (!arms.empty() || !core_arms.empty()) {
      const std::string done = done_label(c);
      for (std::size_t i = 0; i < core_arms.size(); ++i) {
        const std::string &cls = core_arms[i].second;
        const std::string r = c.reg(a);
        int opened = 0;
        if (cls == "NilClass" || cls == "FalseClass" || cls == "TrueClass") {
          const int tag = cls == "NilClass" ? kTagNil : cls == "FalseClass" ? kTagFalse : kTagTrue;
          std::string hit;
          if (!word_layout()) {
            hit = tag_is(c, load_tag(c, r), tag);
          } else {
            const std::string w = load_word(c, r);
            hit = c.fresh();
            c.line("(let " + hit + " bool (eq " + wty() + " " + w + " " + wconst(word_of_tag(tag)) + "))");
          }
          c.line("(if " + hit + " (then");
          opened = 1;
        } else if (cls == "Symbol") {
          std::string hit;
          if (!word_layout()) {
            hit = tag_is(c, load_tag(c, r), kTagSym);
          } else {
            const std::string w = load_word(c, r), m = c.fresh();
            hit = c.fresh();
            c.line("(let " + m + " " + wty() + " (and " + wty() + " " + w + " " + wconst(sym_mask()) + "))");
            c.line("(let " + hit + " bool (eq " + wty() + " " + m + " " + wconst(2) + "))");
          }
          c.line("(if " + hit + " (then");
          opened = 1;
        } else if (cls == "String") {
          (void)open_if_kind(c, r, kGcStr, kTagStr, opened);
        } else if (cls == "Array") {
          (void)open_if_kind(c, r, kGcAry, kTagAry, opened);
        } else if (cls == "Hash") {
          (void)open_if_kind(c, r, kGcHash, kTagHash, opened);
        }
        if (opened > 0) {
          emit_arm(core_arms[i].first, {cls}, sfx + "c" + std::to_string(i));
          c.line("(goto " + done + ")");
          for (int k = 0; k < opened; ++k) c.line("))");
        }
      }
      if (!arms.empty()) {
        const std::string word = obj_cls_word(c, c.reg(a));
        for (std::size_t i = 0; i < arms.size(); ++i) {
          std::string hit;
          for (const std::string &cls : arms[i].second) {
            const std::string p = class_cell(c, cls), w = c.fresh(), eq = c.fresh();
            c.line("(let " + w + " long (load long " + p + "))");
            if (hit.empty()) {
              c.line("(let " + eq + " bool (eq long " + word + " " + w + "))");
              hit = eq;
            } else {
              c.line("(if " + hit + " (then) (else (let " + eq + " bool (eq long " + word + " " + w + ")) (set " + hit + " " + eq + ")))");
            }
          }
          c.line("(if " + hit + " (then");
          emit_arm(arms[i].first, arms[i].second, sfx + std::to_string(i));
          c.line("(goto " + done + ")");
          c.line("))");
        }
      }
      c.no_recv_guard = true;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "g", closed_blk);
      c.no_recv_guard = false;
      c.line("(label " + done + ")");
      g_direct_sites.insert({&c.irep, in.pc});
      return;
    }
  }
  // a send's dispatch also reaches the program's top-level methods (kSend, kPublic): they are the program's defs too
  bool native = sh.native_names.count(name) != 0;
  // MODULE_BLOCKLESS: a module loaded later may define an iterator's name (index, find) as a method of its own class, and
  // mrbbc_blockless raises for such a receiver
  if (g_module_mode && !has_blk && k == 0) {
    const SendRow *const iter = send_row(name, n, false);
    native = native || (iter != nullptr && std::string_view(iter->call.fn) == "mrbbc_blockless");
  }
  // (a name only a run-time accessor may answer dispatches too, see below)
  bool dispatch = sh.defined.count(name) != 0 || native;
  if (c.core_first) dispatch = native = false;  // (CORE_FIRST's arm: the receiver is a core value no program method answers)
  // ObjectSpace.each_object on the constant ObjectSpace is the host's also when the program defines a method of the name
  if (name == "each_object" && sh.host_const_recv == "ObjectSpace") dispatch = false;
  // File.basename(path) and File.extname(path) on the constant File: the host's (mrbbc_send_more) also when the program
  // defines a method of the name (a top-level basename, private on every object): File's singleton method comes first
  if (dispatch && !native && !has_blk && n == 1 && k == 0 && mode == SendMode::kDirect && sh.host_const_recv == "File" &&
      (name == "basename" || name == "extname"))
    dispatch = false;
  // IO.popen, IO.pipe and IO.for_fd, with or without a block (mrbbc_io_open_send): on the core's IO its singleton method
  // comes before any instance method of the name; when the program may define IO too, only for a name it does not define
  // (the runtime then checks the constant's value). Process.fork the same way (mrbbc_fork).
  const auto host_const_is = [&](const char *cls) {
    return sh.host_const_recv == cls || (!dispatch && sh.host_const_recv.empty() && sh.host_const_maybe == cls);
  };
  const bool io_open = (name == "popen" && n >= 1) || (name == "pipe" && n <= 2) || (name == "for_fd" && n >= 1 && !has_blk);
  const bool proc_fork = name == "fork" && n == 0 && k == 0;
  // Process.fork where the program defines a fork on some class (a prelude's Thread.fork): Process's own method of the name when it
  // has one, else the host's (mrbbc_fork_send)
  if (mode == SendMode::kDirect && proc_fork && dispatch && (sh.host_const_recv == "Process" || sh.host_const_maybe == "Process")) {
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "ionil" + std::to_string(in.pc) + sfx);
    c.line("(eval (call void &\"mrbbc_fork_send\" " + c.reg(a) + " " + blk + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
    return;
  }
  if (mode == SendMode::kDirect && ((io_open && host_const_is("IO")) || (proc_fork && host_const_is("Process")))) {
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "ionil" + std::to_string(in.pc) + sfx);
    sh.shadow.insert(name);
    if (proc_fork) {
      c.line("(eval (call void &\"mrbbc_fork\" " + c.reg(a) + " " + c.reg(a) + " " + blk + "))");
    } else {
      const CallArgs ca = emit_call_args(c, "ioargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
      c.line("(eval (call void &\"mrbbc_io_open_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + " " + blk +
             " @\"" + symbol_data(sh, name) + "\"))");
    }
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // a class method of File, Dir or FileUtils (host_class_method) on that constant (host_const_name): the host's call. Its
  // arguments' conversions run no program code (a path is a String), so there is no unwind check. The program's instance
  // methods of the name (dispatch) do not take it: the class's own singleton method comes first in the lookup (Prism's
  // Location#join next to File.join), nor a native gem's (StringIO#size next to File.size).
  // Marshal's may be a gem's (mrbbc_host_const_send), which runs program code: the unwind check follows it.
  if (!has_blk && k <= 1 && mode == SendMode::kDirect && !sh.host_const_recv.empty() &&
      host_class_method(sh.host_const_recv, name, n, k)) {
    const CallArgs ca = emit_call_args(c, "hcargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    // (a name the program defines on another class is the host's here all the same, so its run-time define_method may take it)
    if (sh.defined.count(name) == 0) sh.shadow.insert(name);
    if (k == 0) {
      c.line("(eval (call void &\"mrbbc_host_const_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" +
             symbol_data(sh, name) + "\"))");
    } else {
      c.line("(eval (call void &\"mrbbc_host_const_send_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(a + n + 1) + " " + c.reg(a + n + 2) + " @\"" + symbol_data(sh, name) + "\"))");
    }
    if (sh.host_const_recv == "Marshal") emit_unwind_check(c);
    return;
  }
  // recv.private_class_method(*names) of an explicit receiver (Singleton.included): the declaration a self call of it is (mrbbc_metadef,
  // NoMethodError for a value that is no class); the scans of visibility declarations see any call of the name
  if (mode == SendMode::kDirect && !dispatch && !has_blk && k == 0 && n != 0 && name == "private_class_method") {
    const CallArgs ca = emit_call_args(c, "pcmargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    int which = 0;
    metadef_method(name, which);
    c.line("(eval (call void &\"mrbbc_metadef\" " + c.reg(a) + " " + c.reg(a) + " " + ca.argv + " " + ca.argc + " (const int " +
           num(which) + ")))");
    return;
  }
  // the same call on a constant of the name the program may define too (const_may_be_program), with no program method of
  // the name: the host's call still, which runs it for the core's class and raises NoMethodError for the program's
  if (!dispatch && !has_blk && k <= 1 && mode == SendMode::kDirect && sh.host_const_recv.empty() &&
      !sh.host_const_maybe.empty() && host_class_method(sh.host_const_maybe, name, n, k)) {
    const CallArgs ca = emit_call_args(c, "hcargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    sh.shadow.insert(name);
    if (k == 0) {
      c.line("(eval (call void &\"mrbbc_host_const_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" +
             symbol_data(sh, name) + "\"))");
    } else {
      c.line("(eval (call void &\"mrbbc_host_const_send_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(a + n + 1) + " " + c.reg(a + n + 2) + " @\"" + symbol_data(sh, name) + "\"))");
    }
    if (sh.host_const_maybe == "Marshal") emit_unwind_check(c);
    return;
  }
  // The builtins with a runtime call of their own, on R[a]: combination(k) with or without a block, members and with(**changes)
  // of a Data or a Struct, sort! without a block and push(*ary). Each is a NoMethodError for another receiver.
  const bool own_call = (name == "combination" && k == 0 && n == 1) || (name == "members" && !has_blk && n == 0 && k == 0) ||
                        (name == "with" && !has_blk && n != 15 && k != 15) || (name == "sort!" && !has_blk && n == 0 && k == 0) ||
                        (name == "push" && !has_blk && n == 15 && k == 0);
  auto emit_own_call = [&] {
    if (name == "combination") {
      const std::string blk = has_blk ? c.reg(block_reg(a, n, 0)) : nil_block(c, "cbblk" + std::to_string(in.pc) + sfx);
      c.line("(eval (call void &\"mrbbc_combination\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + blk + "))");
      if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
      else emit_unwind_check(c);
    } else if (name == "members") {
      c.line("(eval (call void &\"mrbbc_data_members\" " + c.reg(a) + " " + c.reg(a) + "))");
    } else if (name == "with") {
      const CallArgs ca = emit_call_args(c, "withargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
      c.line("(eval (call void &\"mrbbc_data_with\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + "))");
    } else if (name == "sort!") {
      c.line("(eval (call void &\"mrbbc_ary_sort_bang\" " + c.reg(a) + " " + c.reg(a) + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_ary_push_splat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
    }
  };
  if (own_call && !dispatch) {
    sh.shadow.insert(name);
    emit_own_call();
    return;
  }
  // ObjectSpace.each_object(mod) { } of a program that defines none (mrbbc_each_object; another receiver is a NoMethodError).
  // Stack objects are off for a program that names it (stk_prepare), so every instance is in the heap it walks.
  if (name == "each_object" && !dispatch && k == 0 && n <= 1) {
    const std::string mod = n == 1 ? c.reg(a + 1) : nil_block(c, "eomod" + std::to_string(in.pc) + sfx);
    const std::string blk = has_blk ? c.reg(block_reg(a, n, 0)) : nil_block(c, "eoblk" + std::to_string(in.pc) + sfx);
    c.line("(eval (call void &\"mrbbc_each_object\" " + c.reg(a) + " " + c.reg(a) + " " + mod + " (const long " + num(n) + ") " +
           blk + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
    return;
  }
  // to_enum(:m, args, key: value) (and with a size block): the keyword Hash is the last argument of the Enumerator, which its
  // each passes to the method as keywords (mrbbc_to_enum_kw; the runtime calls mrbbc_user_call_kw, which the program then has)
  if ((name == "to_enum" || name == "enum_for") && !dispatch && k != 0 && n <= 15) {
    sh.user_call_kw = true;
    const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    if (has_blk) {
      c.line("(eval (call void &\"mrbbc_to_enum_kw_size\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(block_reg(a, n, k)) + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_to_enum_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
    }
    emit_unwind_check(c);
    return;
  }
  // to_enum(:m, args) { size }: the block gives the Enumerator's size (mrbbc_to_enum_size)
  if ((name == "to_enum" || name == "enum_for") && !dispatch && has_blk && k == 0 && n <= 14) {
    const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_to_enum_size\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, 0)) + "))");
    emit_unwind_check(c);
    return;
  }
  if ((name == "to_enum" || name == "enum_for") && !dispatch && !has_blk && k == 0 && n <= 15) {
    const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_to_enum\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
    emit_unwind_check(c);
    return;
  }
  // obj.singleton_class.alias_method(new, old) (singleton_alias_site): singleton_class leaves obj in R[a], and alias_method
  // aliases obj's singleton method (mrbbc_alias_singleton_dyn; the value is the new name's Symbol, CRuby's)
  if (name == "singleton_class" && !dispatch && sh.singleton_class_sites.count({&c.irep, in.pc}) != 0) return;
  // remove_method of names, class_eval of a self-free literal block and define_method on obj.singleton_class: obj's singleton
  // methods (mrbbc_remove_singleton; the block run with obj as self, its defs singleton methods of obj; define_singleton_method)
  {
    auto scl = sh.singleton_calls.find({&c.irep, in.pc});
    if (scl != sh.singleton_calls.end() && !dispatch) {
      if (scl->second == kSclRemove || scl->second == kSclPrepend) {
        const CallArgs ca = emit_call_args(c, "rmargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
        c.line("(eval (call void &\"" + std::string(scl->second == kSclRemove ? "mrbbc_remove_singleton" : "mrbbc_prepend_singleton") +
               "\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
        return;
      }
      if (scl->second == kSclEval && has_blk) {
        c.line("(eval (call void &\"mrbbc_instance_eval\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(block_reg(a, 0, 0)) + "))");
        emit_block_site(c, c.reg(a), in.pc + in.len);
        return;
      }
      if (scl->second == kSclDefine && name == "define_method") {
        lower_define_method(c, sh, in, "define_singleton_method", a, n, has_blk, true, "(const long 0)");
        return;
      }
    }
  }
  if (name == "alias_method" && !dispatch && sh.singleton_alias_sites.count({&c.irep, in.pc}) != 0) {
    c.line("(eval (call void &\"mrbbc_alias_singleton_dyn\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(a + 2) + " @\"mrbbc_dyn_shadow\"))");
    return;
  }
  // singleton_class as a value (mrbbc_singleton_class: the one singleton class value of a class, a module or an object), and the
  // Module methods of a class or a singleton class value (mrbbc_mod_op): a program that defines no method of the name
  if (!dispatch && !has_blk && k == 0 && n == 0 && name == "singleton_class") {
    sh.shadow.insert(name);
    c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(a) + " " + c.reg(a) + "))");
    return;
  }
  {
    int mop = 0;
    if (!dispatch && !has_blk && k == 0 && mod_op_method(name, n, mop)) {
      sh.shadow.insert(name);
      const CallArgs ca = emit_call_args(c, "modargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
      const bool attr = mop >= kMoAttrReader && mop <= kMoAttrAccessor;
      c.line("(eval (call void &\"mrbbc_mod_op\" " + c.reg(a) + " " + c.reg(a) + " " + ca.argv + " " + ca.argc + " (const int " +
             num(mop) + ") (const int " + num(sh.dyn_reader) + ") (const int " + num(sh.dyn_writer) + ") " +
             (attr ? "@\"mrbbc_dyn_shadow\"" : "(const long 0)") + "))");
      return;
    }
  }
  // recv.private_class_method(names), and module_function(names) of a receiver, which only a send reaches (it is private):
  // the declaration on the receiver (mrbbc_metadef, as a self call's)
  if (!dispatch && !has_blk && k == 0 && n >= 1 && n != 15 &&
      (name == "private_class_method" || (name == "module_function" && mode == SendMode::kSend))) {
    sh.shadow.insert(name);
    const CallArgs ca = emit_call_args(c, "metaargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_metadef\" " + c.reg(a) + " " + c.reg(a) + " " + ca.argv + " " + ca.argc + " (const int " +
           num(name == "module_function" ? kMetaModuleFunc : kMetaPrivateClass) + ")))");
    return;
  }
  // recv.define_method(name) { ... } and recv.define_singleton_method (a program that defines neither): see lower_define_method
  if ((name == "define_method" || name == "define_singleton_method") && !dispatch && k == 0 &&
      ((n == 1 && has_blk) || (n == 2 && !has_blk))) {
    lower_define_method(c, sh, in, name, a, n, has_blk, name == "define_singleton_method", "(const long 0)");
    return;
  }
  // Class.new(superclass) { ... } and Struct.new(:a, ...) { ... } (class_exec_site): the new class, then its block run with
  // the class as self and its argument (mrbbc_class_new_blk, mrbbc_class_exec); a break out of the block is the call's value
  auto struct_options = [&] {
    // the class's name (struct_names): R[a+1]
    if (n != 15 && sh.struct_sites.at({&c.irep, in.pc}).size() < n) c.line("(eval (call void &\"mrbbc_struct_named\" " + c.reg(a) + " " + c.reg(a + 1) + "))");
    emit_struct_kwinit(c, sh, a);
  };
  // Struct.new of member names known at run time (struct_dyn_site)
  if (name == "new" && sh.struct_dyn_sites.count({&c.irep, in.pc}) != 0) {
    const CallArgs ca = emit_call_args(c, "structargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_struct_new_dyn\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + " (const int " +
           num(sh.dyn_reader) + ") (const int " + num(sh.dyn_writer) + ") @\"mrbbc_dyn_shadow\"))");
    if (has_blk) {
      c.line("(eval (call void &\"mrbbc_class_exec\" " + c.reg(a) + " " + c.reg(block_reg(a, n, k)) + "))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
    }
    return;
  }
  // Enumerator.new(size) { |y| ... } of a program that names Enumerator, before the new of any other class
  if (name == "new" && has_blk && n == 1 && k == 0 && sh.enumerator && !sh.enumerator_new) {
    const std::string made = c.fresh(), is = c.fresh();
    c.line("(let " + made + " int (call int &\"mrbbc_enumerator_new\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(block_reg(a, n, 0)) + "))");
    c.line("(let " + is + " bool (eq int " + made + " (const int 0)))");
    c.line("(if " + is + " (then");
    sh.enumerator_new = true;
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "e", closed_blk);
    sh.enumerator_new = false;
    c.line("))");
    return;
  }
  // gsub(pattern, "a" => "b") and its kin: the pairs are the Hash of the replacements
  if (!dispatch && !has_blk && n == 1 && k != 0 && k != 15 && (name == "gsub" || name == "sub" || name == "gsub!" || name == "sub!")) {
    c.line("(copy " + vsize() + " " + c.reg(a + 2) + " " + emit_kw_hash(c, "subkw" + std::to_string(in.pc) + sfx, a + 2, k) + ")");
    lower_send(c, sh, in, name, a, 2, 0, false, mode, sfx + "p");
    return;
  }
  if (name == "new" && has_blk && (k == 0 || sh.struct_sites.count({&c.irep, in.pc}) != 0) && sh.class_exec_sites.count({&c.irep, in.pc}) != 0) {
    const unsigned breg = block_reg(a, n, k);
    const auto site = sh.struct_sites.find({&c.irep, in.pc});
    if (site != sh.struct_sites.end() && (site->second.size() == n || site->second.size() + 1 == n)) {
      c.line("(eval (call void &\"mrbbc_struct_new\" " + c.reg(a) + " " + c.reg(a) + "))");
      for (const auto &m : site->second) {
        // (in this order: EVAL_ORDER)
        const std::string iv = sym_cstr(sh, "@" + std::get<0>(m)), set = sym_cstr(sh, std::get<0>(m) + "="), get = sym_cstr(sh, std::get<0>(m));
        c.line("(eval (call void &\"mrbbc_struct_member\" " + c.reg(a) + " " + get + " " + set + " " + iv + " (const long " +
               num(std::get<1>(m)) + ") (const long " + num(std::get<2>(m)) + ")))");
      }
      struct_options();
      c.line("(eval (call void &\"mrbbc_class_exec\" " + c.reg(a) + " " + c.reg(breg) + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_class_new_blk\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
             c.reg(n == 1 ? a + 1 : a) + " " + c.reg(breg) + "))");
    }
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // Data.define(:a, ...) of literal members (Shared::data_sites): the class (mrbbc_data_define, which checks the receiver is
  // the builtin Data), each member's reader, then the literal block run as a class block (mrbbc_class_exec)
  if (name == "define" && k == 0 && sh.data_sites.count({&c.irep, in.pc}) != 0) {
    const auto members = sh.data_sites.at({&c.irep, in.pc});
    // a program with a `define` of its own (zendesk_api's Data): the receiver decides, and another one's is an ordinary call
    std::string own;
    if (sh.defined.count(name) != 0) {
      own = done_label(c);
      const std::string other = c.fresh();
      const std::string core = c.fresh();
      c.line("(let " + core + " int (call int &\"mrbbc_core_data_p\" " + c.reg(a) + "))");
      c.line("(let " + other + " bool (eq int " + core + " (const int 0)))");
      c.line("(if " + other + " (then");
      sh.data_sites.erase({&c.irep, in.pc});
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "own", closed_blk);
      sh.data_sites[{&c.irep, in.pc}] = members;
      c.line("(goto " + own + ")))");
    }
    c.line("(eval (call void &\"mrbbc_data_define\" " + c.reg(a) + " " + c.reg(a) + "))");
    for (const auto &m : members) {
      c.line("(eval (call void &\"mrbbc_data_member\" " + c.reg(a) + " @\"" + symbol_data(sh, m.first) + "\" (const long " +
             num(m.second) + ")))");
    }
    if (has_blk) {
      c.line("(eval (call void &\"mrbbc_class_exec\" " + c.reg(a) + " " + c.reg(block_reg(a, n, 0)) + "))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
    }
    if (!own.empty()) c.line("(label " + own + ")");
    return;
  }
  // Module#ruby2_keywords(names...) (a `class << self` body's call is an explicit one on the singleton class), nil, and
  // Proc#ruby2_keywords, the Proc (mrbbc_ruby2_keywords)
  if (!dispatch && !has_blk && name == "ruby2_keywords" && k == 0 && n != 15) {
    const CallArgs ca = emit_call_args(c, "r2kargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_ruby2_keywords\" " + c.reg(a) + " " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
    return;
  }
  // Hash.ruby2_keywords_hash(hash), a flagged copy, and Hash.ruby2_keywords_hash?(hash)
  if (!dispatch && !has_blk && (name == "ruby2_keywords_hash" || name == "ruby2_keywords_hash?") && k == 0 && n == 1) {
    c.line("(eval (call void &\"mrbbc_r2k_hash\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(name.back() == '?' ? 1 : 0) + ")))");
    return;
  }
  // class_eval, module_eval, class_exec and module_exec with a literal block (Shared::eval_sites): the block runs with the
  // receiver as self (mrbbc_eval_blk: a class or module, NoMethodError otherwise), and its value is the call's
  {
    auto ev = sh.eval_sites.find({&c.irep, in.pc});
    if (ev != sh.eval_sites.end() && has_blk && k == 0 && n != 15 && !dispatch) {
      const CallArgs ca = emit_call_args(c, "evargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
      c.line("(eval (call void &\"mrbbc_eval_blk\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(block_reg(a, n, 0)) + " (const int " + num(ev->second) + ") @\"" + symbol_data(sh, name) + "\"))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
      return;
    }
  }
  // class_eval, module_eval, class_exec and module_exec of any receiver with a block that is not a class block (a block value,
  // `k.class_eval(&blk)`, or a literal block of a receiver the lowering does not know): the block runs with the receiver as
  // self, as instance_exec's does (mrbbc_eval_blk_val: a class or module, NoMethodError otherwise); a def in it stays refused
  if ((name == "class_eval" || name == "module_eval" || name == "class_exec" || name == "module_exec") && has_blk &&
      k == 0 && !dispatch && ((name == "class_exec" || name == "module_exec") || n == 0)) {
    const CallArgs ca = emit_call_args(c, "evargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
    const int ek = name == "class_exec" || name == "module_exec" ? kEvalClassExec : kEvalClass;
    c.line("(eval (call void &\"mrbbc_eval_blk_val\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, 0)) + " (const int " + num(ek) + ") @\"" + symbol_data(sh, name) + "\"))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // instance_exec(args) { ... } (a block value too, a splat of arguments; no keywords): the block runs with the receiver as
  // self and gets the arguments (mrbbc_instance_exec); its value is the call's
  // with keyword arguments: mrbbc_instance_exec_kw runs a block (its keyword parameters take them), or gives the number of the
  // program method of a Method block, which is called here with the keyword flag
  if (name == "instance_exec" && has_blk && k != 0 && !dispatch) {
    const CallArgs ca = emit_call_args(c, "ieargv" + std::to_string(in.pc), c.reg(a), a, n, k);
    const std::string id = c.fresh(), go = c.fresh();
    sh.param_shapes = true;
    sh.user_call_kw = true;
    c.line("(let " + id + " int (call int &\"mrbbc_instance_exec_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, k)) + " " + ca.kw + " @\"mrbbc_blk_shapes\"))");
    const std::string nb = nil_block(c, "ienil" + std::to_string(in.pc));
    c.line("(let " + go + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + go + " (then) (else (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           nb + " " + ca.argc + " " + ca.kw + "))))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  if (name == "instance_exec" && has_blk && k == 0 && !dispatch) {
    const CallArgs ca = emit_call_args(c, "ieargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_instance_exec\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, 0)) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // recv.call(args, **kw) of a block value or a Method (Proc#call with keyword arguments): mrbbc_call_kw runs a block (its
  // keyword parameters take them), or gives the number of the program method of a Method, called here with the keyword flag
  // (recv[args, **kw] too, when it has an argument: a Proc's or a Method's [] is its call)
  const auto proc_call_kw = [&] {  // (with the block of the call, if it gives one)
    const CallArgs ca = emit_call_args(c, "ckargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    const std::string id = c.fresh(), go = c.fresh();
    sh.param_shapes = true;
    sh.user_call_kw = true;
    c.line("(let " + id + " int (call int &\"" + (has_blk ? "mrbbc_call_kw_blk" : "mrbbc_call_kw") + "\" " + c.reg(a) + " " + ca.argv + " " +
           ca.argc + " " + c.reg(a) + " " + ca.kw + " @\"mrbbc_blk_shapes\"" + (has_blk ? " " + c.reg(block_reg(a, n, k)) : "") + "))");
    const std::string nb = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "cknil" + std::to_string(in.pc) + sfx);
    c.line("(let " + go + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + go + " (then) (else (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           nb + " " + ca.argc + " " + ca.kw + "))))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
  };
  if ((name == "call" || (name == "[]" && n >= 1)) && k != 0 && !dispatch) {
    proc_call_kw();
    return;
  }
  // The same, and recv.call(*args) with or without a block, in a program with a `call` (or `[]`) of its own: a Proc or a Method answers
  // before the program's methods are looked up (mrbbc_proc_p: one that the program gives Proc itself goes the way of the others)
  static const std::string kNotProc = "np";
  if (dispatch && mode == SendMode::kDirect && ((name == "call" && (k != 0 || n == 15)) || (name == "[]" && n >= 1 && k != 0)) &&
      sfx.find(kNotProc) == std::string::npos) {
    const std::string proc_done = done_label(c);
    const std::string blk = c.fresh(), is_blk = c.fresh();
    c.line("(let " + blk + " int (call int &\"mrbbc_proc_p\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\"))");
    c.line("(let " + is_blk + " bool (ne int " + blk + " (const int 0)))");
    c.line("(if " + is_blk + " (then");
    if (k != 0) {
      proc_call_kw();
    } else {
      const CallArgs ca = emit_call_args(c, "pcargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
      if (has_blk) {
        c.line("(eval (call void &\"mrbbc_blk_call_blk\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + c.reg(block_reg(a, n, 0)) + "))");
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else {
        c.line("(eval (call void &\"mrbbc_blk_call\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
        emit_unwind_check(c);
      }
    }
    c.line("(goto " + proc_done + ")))");
    lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + kNotProc, closed_blk);
    c.line("(label " + proc_done + ")");
    return;
  }
  int code = 0, op = 0;
  // A regex literal is compiled to `compile` (the Regexp class's alias of new, with the same arguments): it is lowered as new
  // when its receiver is the builtin Regexp (mrbbc_regexp_compile_check); any other receiver's compile is refused by the
  // runtime's NoMethodError, which a program class's compile method would take the place of otherwise.
  const bool is_compile = name == "compile" && !has_blk && n >= 1 && n <= 3 && k == 0;  // 3: /.../n (its "n")
  // new with arguments and a block (`NavigationDestination.new(id: :x, ...) { |guardian| ... }`): the block goes to the
  // program class's initialize (emit_new; mrbbc_new_blk_check refuses a builtin class's at run time). A Struct.new site with
  // a block stays refused here (struct_sites), and the zero-argument form is zero_new_blk's.
  const bool new_blk_args = name == "new" && has_blk && !dispatch && (n != 0 || k != 0) &&
                            sh.struct_sites.count({&c.irep, in.pc}) == 0;
  const bool is_new = (name == "new" && !has_blk) || is_compile || new_blk_args;
  // a zero-argument builtin takes no block (mruby's ignores one given), so a block is passed and not used
  // Array#first ignores keyword arguments (mruby passes them to it as none: first(n: 1) is first), so a first with keywords
  // is its zero-argument call once the keywords are evaluated
  const bool first_kw = n == 0 && k != 0 && name == "first";
  // a block decides the result of these (max, min, sort, uniq, count; chars and bytes yield), so a call with one is not
  // the zero-argument builtin: it is lowered by its block form below, or refused
  const bool blk_matters = name == "max" || name == "min" || name == "minmax" || name == "sort" || name == "uniq" || name == "count" ||
                           name == "chars" || name == "bytes" || name == "each_index" || name == "split" || name == "uniq!" || name == "sum" ||
                           name == "each";
  const bool zero = n == 0 && (k == 0 || first_kw) && zero_arg_method(name, code) && (!blk_matters || !has_blk);
  const bool binary = !has_blk && n == 1 && k == 0 && binary_method(name, op);
  const bool append = !has_blk && n == 1 && k == 0 && name == "<<";
  // push / append of one or more arguments (mrbbc_push pushes each in turn, so the array is the receiver of each push)
  const bool push = !has_blk && n <= 14 && (k == 0 ? n >= 1 : !dispatch) && (name == "push" || name == "append");
  // include and extend of modules on the receiver (mrbbc_include; a splat too): the value is the receiver
  const bool include_call = !has_blk && k == 0 && n >= 1 && (name == "include" || name == "extend");
  int which = 0;
  const bool reflect = !has_blk && n == 1 && k == 0 && reflection_method(name, which);
  // the one-argument String (and Array) builtins (mrbbc_str_one)
  const bool str1 = !has_blk && n == 1 && k == 0 && str1_method(name, which);
  // chomp and chomp! take zero or one argument, chop and chop! none (mrbbc_str_chomp, by its code)
  const bool str_chomp = !has_blk && k == 0 && str_chomp_method(name, which) &&
                         (which == kStrChomp || which == kStrChompBang ? n <= 1 : n == 0);
  // strip, lstrip, rstrip and their bang forms, and the case mappings downcase, upcase, capitalize, swapcase and their
  // bang forms (mrbbc_str_mut, by its code)
  const bool str_mut = !has_blk && n == 0 && k == 0 && str_mut_method(name, which);
  // the case mappings with option arguments (downcase(:turkic), upcase(:ascii), ...; any count, so that CRuby's "too many
  // options" is raised at run time): mrbbc_str_case_opts, with the receiver and the options in an argument vector
  const bool str_case_opt = !has_blk && k == 0 && n >= 1 && n != 15 && str_mut_method(name, which) && which >= kStrDowncase;
  // byteslice, index and rindex take one or two arguments (mrbbc_str_idx, by its code)
  const bool str_idx = !has_blk && (n == 1 || n == 2) && k == 0 && str_idx_method(name, which);
  // center, ljust and rjust take the width and an optional pad String (mrbbc_str_justify, by its code)
  const bool str_just = !has_blk && (n == 1 || n == 2) && k == 0 && str_just_method(name, which);
  // encode and encode! with 0 or 2 positional arguments, or with keyword options (invalid:, undef:) (mrbbc_str_encode2 / mrbbc_str_encode_opts)
  const bool encode_kw = !has_blk && ((n == 1 && k != 0 && k != 15) || ((n == 0 || n == 2) && k != 15)) &&
                         (name == "encode" || name == "encode!");
  // merge with keyword pairs and no positional argument (h.merge("k" => v)): the pairs form the other Hash (mrbbc_hash_merge)
  const bool merge_kw = !has_blk && n == 0 && k != 0 && name == "merge";
  // method_defined? and const_defined? (one or two arguments for the latter) of a class or module (mrbbc_mod_query)
  const bool mod_query = !has_blk && k == 0 && mod_query_method(name, which) &&
                         (n == 1 || n == 2);  // (the second argument: const_defined?'s and the *_method_defined?'s inherit flag)
  // tap takes no arguments (a block is required at run time, but the call lowers without one too) (mrbbc_tap)
  const bool tap = n == 0 && k == 0 && name == "tap";
  // the methods of CRuby's uri library (uri_method, mrbbc_uri_send) in a program that reads URI; encode_www_form of
  // `key: value` pairs takes them as its Hash, as CRuby does
  const bool uri = sh.uses_uri && !has_blk &&
                   ((k == 0 && uri_method(name, n)) || (n == 0 && k != 0 && name == "encode_www_form"));
  // class_eval, module_eval, class_exec, module_exec (a block of any kind) and instance_exec(args) { } of a receiver the
  // program's method of the name (CodeGenerator::MethodSet#class_eval) does not answer: the builtin, in the chain's branch
  // the lookup found nothing in (mrbbc_eval_blk_val, mrbbc_instance_exec); without a program method of the name the
  // forms before the chain take the call
  const bool eval_blk_dyn = dispatch && has_blk && k == 0 && n != 15 &&
      (((name == "class_eval" || name == "module_eval") && n == 0) || name == "class_exec" || name == "module_exec");
  const bool inst_exec_dyn = dispatch && has_blk && k == 0 && n != 15 && name == "instance_exec";
  // respond_to?(name, include_all): CRuby's answer, which counts a private or protected method only with include_all
  // (mruby 4.0's counts them either way; mrbbc_respond_to)
  const bool reflect2 = !has_blk && n == 2 && k == 0 && name == "respond_to?";
  int rx_which = 0;
  const bool regex = !has_blk && n == 1 && k == 0 && regex_method(name, rx_which);
  // sub and gsub with a String replacement, scan with a pattern, and split with a pattern and optional limit.
  const bool pattern_str = !has_blk && k == 0 &&
      ((n == 2 && (name == "sub" || name == "gsub")) || (n == 1 && name == "scan") ||
       ((n == 1 || n == 2) && name == "split"));
  int acc_which = 0;
  unsigned acc_lo = 0, acc_hi = 0;
  // the Hash and Array accessor builtins (mrbbc_acc_fn): a block form of fetch and delete would run it, so those refuse
  // one; a block given to [] is ignored, as mruby's does
  const bool acc_fn = k == 0 && acc_method(name, acc_which, acc_lo, acc_hi) && n >= acc_lo && n <= acc_hi &&
                      (!has_blk || acc_which == kASlice);
  // round(half: mode) and round(digits, half: mode): the keyword and its value are R[a+n+1] and R[a+n+2] (mrbbc_round_half)
  const bool round_half = !has_blk && k == 1 && (n == 0 || n == 1) && name == "round";
  // with_index(offset) and each_with_index with a block that a blockless map, each, select, ... was fused into (its kind;
  // -1 for any other call): mrbbc_with_index
  int wi_kind = -1;
  if (has_blk && k == 0 && ((name == "with_index" && n <= 1) || (name == "each_with_index" && n == 0))) {
    const auto wi = sh.with_index_sites.find({&c.irep, in.pc});
    if (wi != sh.with_index_sites.end()) wi_kind = wi->second;
  }
  const bool each_with_index = has_blk && n == 0 && k == 0 && name == "each_with_index" && wi_kind < 0;
  // (without a block too: an Enumerator's with_index(offset) / with_object(obj) is another Enumerator, mrbbc_with_index's nil block)
  const bool with_index_enum = k == 0 && n <= 1 && name == "with_index" && wi_kind < 0;
  const bool with_object = k == 0 && n == 1 && name == "with_object";
  // WeakRef#__getobj__ and WeakRef#weakref_alive? (mrbbc_weakref_getobj, mrbbc_weakref_alive_p): the runtime raises NoMethodError
  // for another receiver. A program that defines the name itself keeps its own method (sh.defined) and these are what the call
  // falls back to; beside a method_missing that is mrbbc_send_core, which has the two as well.
  const bool weakref_name = !has_blk && k == 0 && n == 0 && (sh.defined.count(name) == 0 || !method_missing_forwards(sh, n));
  const bool weakref_getobj = weakref_name && name == "__getobj__";
  const bool weakref_alive = weakref_name && name == "weakref_alive?";
  // Dir.foreach(path) { |entry| } on the constant Dir (mrbbc_dir_foreach)
  const bool dir_foreach = has_blk && n == 1 && k == 0 && name == "foreach" && !native && mode == SendMode::kDirect &&
                           sh.host_const_recv == "Dir";
  // Dir.glob(pattern) { |path| } on the constant Dir (mrbbc_dir_glob_blk): each match yielded, nil
  const bool dir_glob_blk = has_blk && n == 1 && k == 0 && name == "glob" && !native && mode == SendMode::kDirect &&
                            (sh.host_const_recv == "Dir" || sh.host_const_maybe == "Dir");
  // Dir.glob(pattern, base: dir) with or without a block on the constant Dir (mrbbc_dir_glob_base)
  const bool dir_glob_base = n == 1 && k == 1 && name == "glob" && !native && mode == SendMode::kDirect &&
                             (sh.host_const_recv == "Dir" || sh.host_const_maybe == "Dir");
  // String#each_line([sep][, chomp: bool]) { |line| } and IO#each_line (mrbbc_each_line): the keyword pair, when there is
  // one, is R[a+n+1] and R[a+n+2]
  const bool each_line = has_blk && n <= 1 && k <= 1 && name == "each_line";
  // Array.new(size) with a closed block: each element is the block's value for its index (mrbbc_array_new_blk)
  const bool array_new_blk = has_blk && n == 1 && k == 0 && name == "new" && closed_blk;
  // a blockless each_with_index is the array of [element, index] pairs here (mrbbc_ary_each_with_index); see the runtime
  // for the limit
  const bool enum_pairs = !has_blk && n == 0 && k == 0 &&
      (name == "each_with_index" || (name == "with_index" && sh.char_index_sites.count({&c.irep, in.pc}) != 0));
  // String#to_i(base), count(obj), Array#take(n), Array#delete_at(index) and replace(other), any?(pattern), none?(pattern),
  // all?(pattern), Integer#div(other), Array#pop(n) and Encoding.find(name) (mrbbc_send1_more); with a program method of
  // the name (dispatch), the builtin of a receiver that has none (String#count beside Prism's CodeUnitsCache#count)
  const int send1_more = (!has_blk && n == 1 && k == 0)
      ? (name == "to_i" ? kS1ToI : name == "count" ? kS1Count : name == "take" ? kS1Take : name == "delete_at" ? kS1DeleteAt :
         name == "replace" ? kS1Replace : name == "clock_gettime" ? kS1ClockGettime :
         name == "slice!" ? kS1SliceBang : name == "cover?" ? kS1Cover : name == "each_slice" ? kS1EachSlice :
         name == "each_cons" ? kS1EachCons : name == "default=" ? kS1HashDefaultEq : name == "default_proc=" ? kS1HashDefaultProcEq :
         name == "begin" ? kS1MatchBegin : name == "end" ? kS1MatchEnd : name == "offset" ? kS1MatchOffset :
         name == "any?" ? kS1AnyP : name == "none?" ? kS1NoneP : name == "all?" ? kS1AllP : name == "div" ? kS1Div :
         name == "pop" ? kS1PopN : name == "find" ? kS1Find : -1) : -1;
  // count, none?, delete_if, sort, sort! and inject and reduce with a block, each_cons(n) and Integer#step(limit[, step])
  // (mrbbc_blk_misc)
  // sub, gsub, sub!, gsub! and scan of a pattern with a block (each match yielded, $~ set) and zip(*others) with a block
  // grep and grep_v with a block, fill with a block (no argument, a start, a start and a length, or a Range), and uniq and
  // uniq! with a block, partition, sort_by!, max_by and min_by with a block, and Hash#each_pair (mrbbc_blk_misc)
  // With a program method of the name (dispatch: mruby's Enumerable in Ruby has these), the builtin still answers a receiver
  // that has none, as an Array. Each raises NoMethodError for a receiver it does not handle (enum_elements, or
  // mrbbc_blk_misc's Array, String and Integer checks), as the program's lookup would.
  const int blk_misc = (has_blk && k == 0)
      ? (n == 0 && name == "count" ? kBCount : n == 0 && name == "none?" ? kBNone : n == 0 && name == "delete_if" ? kBDeleteIf :
         n == 0 && name == "sort" ? kBSort : n == 0 && name == "sort!" ? kBSortBang : n <= 1 && name == "inject" ? kBInject :
         n <= 1 && name == "reduce" ? kBReduce :
         n == 1 && name == "each_cons" ? kBEachCons : (n == 1 || n == 2) && name == "step" ? kBStep :
         n == 1 && name == "sub" ? kBSub : n == 1 && name == "gsub" ? kBGsub : n == 1 && name == "sub!" ? kBSubBang :
         n == 1 && name == "gsub!" ? kBGsubBang : n == 1 && name == "scan" ? kBScan : n <= 14 && name == "zip" ? kBZip :
         n == 1 && name == "each_slice" ? kBEachSlice : n == 1 && name == "grep" ? kBGrep :
         n == 1 && name == "grep_v" ? kBGrepV : n <= 2 && name == "fill" ? kBFill : n == 0 && name == "uniq" ? kBUniq :
         n == 0 && name == "uniq!" ? kBUniqBang : n == 0 && name == "partition" ? kBPartition :
         n == 0 && name == "sort_by!" ? kBSortByBang : n <= 1 && name == "max_by" ? kBMaxBy : n <= 1 && name == "min_by" ? kBMinBy :
         n == 0 && name == "each_pair" ? kBEachPair : n == 0 && name == "sum" ? kBSum : n == 0 && name == "bsearch" ? kBBsearch : n == 0 && name == "bsearch_index" ? kBBsearchIndex :
         // without a program method of the name, each_line has its own lowering (mrbbc_each_line)
         n == 0 && name == "each_line" && dispatch ? kBEachLine : -1)
      : -1;
  // slice!, rotate and rotate!, unshift and prepend (a splat too), tr, tr!, tr_s and tr_s!, zip and transpose, File.extname
  // and File.basename, sub! and gsub! with a String replacement, grep and grep_v, fill, and Complex.polar and Complex.rect
  // (rectangular), dig, Array#at, Hash#except, slice (a Hash's keys, or an Array's or a String's []), values_at, !~,
  // has_key? and member?, flatten! and compact!, intersect?, one? and all? without a block, to_hash, lines, ceil and
  // reverse! (mrbbc_send_more)
  const int send_more = (!has_blk && k == 0)
      ? ((n == 1 || n == 2) && name == "slice!" ? kXSliceBang : n <= 1 && name == "rotate" ? kXRotate :
         n <= 1 && name == "rotate!" ? kXRotateBang :
         (name == "unshift" || name == "prepend") ? (n == 15 ? kXUnshiftSplat : kXUnshift) :
         n == 2 && name == "tr" ? kXTr : n == 2 && name == "tr!" ? kXTrBang : n == 2 && name == "tr_s" ? kXTrS :
         n == 2 && name == "tr_s!" ? kXTrSBang : n <= 14 && name == "zip" ? kXZip : n == 0 && name == "transpose" ? kXTranspose :
         n == 1 && name == "extname" ? kXExtname : n == 1 && name == "basename" ? kXBasename :
         n == 2 && name == "sub!" ? kXSubBang : n == 2 && name == "gsub!" ? kXGsubBang :
         n == 1 && name == "grep" ? kXGrep : n == 1 && name == "grep_v" ? kXGrepV : n >= 1 && n <= 3 && name == "fill" ? kXFill :
         n >= 1 && n <= 2 && name == "polar" ? kXCpxPolar :
         n >= 1 && n <= 2 && (name == "rect" || name == "rectangular") ? kXCpxRect :
         (n == 1 || n == 2) && name == "step" ? kXStep : (n == 1 || n == 2) && name == "inject" ? kXInject :
         (n == 1 || n == 2) && name == "reduce" ? kXReduce :
         n >= 1 && name == "dig" ? kXDig : n == 1 && name == "at" ? kXAt : name == "except" ? kXExcept :
         name == "slice" ? kXSlice : name == "values_at" ? kXValuesAt :
         n == 1 && name == "!~" ? kXNotMatch : n == 1 && name == "has_key?" ? kXHasKey : n == 1 && name == "member?" ? kXMember :
         n == 0 && name == "flatten!" ? kXFlattenBang : n == 0 && name == "compact!" ? kXCompactBang :
         n == 1 && name == "intersect?" ? kXIntersectP : n == 0 && name == "one?" ? kXOneP : n == 0 && name == "all?" ? kXAllP :
         n == 0 && name == "to_hash" ? kXToHash : n == 0 && name == "lines" ? kXLines : n == 0 && name == "ceil" ? kXCeil :
         n != 1 && name == "concat" ? kXConcat : n != 2 && name == "insert" ? kXInsert :
         name == "product" ? kXProduct : n == 0 && name == "reverse!" ? kXReverseBang : -1)
      : (!has_blk && k == 0 && (n == 1 || n == 2) && name == "step") ? kXStep : -1;
  // Exception#backtrace and exception (of no argument or a message; a class's takes what its initialize does, so the
  // runtime checks the count by receiver; a splat and keywords too, as one Array), reverse_each without a block,
  // clamp(min, max) and clamp(range), truncate(digits), and select!, keep_if and filter! with a block (mrbbc_core_more); a block given to the
  // blockless ones is ignored, as mruby's do
  const int core_more = (!has_blk && name == "exception") ? kCmException : (k == 0)
      ? (!has_blk && n == 0 && name == "backtrace" ? kCmBacktrace :
         !has_blk && n == 0 && name == "reverse_each" ? kCmReverseEach :
         !has_blk && (n == 1 || n == 2) && name == "clamp" ? kCmClamp : !has_blk && n == 1 && name == "truncate" ? kCmTruncate :
         // (a splat of arguments, `select!(*args, &block)`: the runtime raises ArgumentError for a non-empty Array)
         has_blk && (n == 0 || n == 15) && name == "select!" ? kCmSelectBang : has_blk && (n == 0 || n == 15) && name == "keep_if" ? kCmKeepIf :
         has_blk && (n == 0 || n == 15) && name == "filter!" ? kCmFilterBang : core_more_method(name, n, has_blk))
      : core_more_kw(name, n, has_blk);
  const bool core_kw = core_more >= 0 && k != 0;
  // Exception#cause, set_backtrace, backtrace_locations and full_message, a Location's lineno and labels, the class variable
  // reflection, const_set, remove_instance_variable and instance_methods, and lazy and a Lazy's force
  // (mrbbc_core_extra)
  // (a program that defines a method of the name too (lineno, union ...): the lookup that finds none on the receiver falls to
  // this builtin, which answers or is the NoMethodError of the name)
  const bool regexp_site = sh.regexp_class_sites.count({&c.irep, in.pc}) != 0;
  int core_extra = (k == 0 && !has_blk) ? core_extra_method(name, n) : -1;
  // Regexp.union and Regexp.escape only where the receiver is the constant Regexp (regexp_class_sites)
  if ((core_extra == kCxRegexpUnion || core_extra == kCxRegexpEscape) && !regexp_site)
    core_extra = -1;
  // rand of a Random (or the Random class, or Kernel), Random.srand, Random#seed, and shuffle, shuffle! and sample with an
  // optional random: keyword (mrbbc_random)
  const int random_fn = (!has_blk && (k == 0 || k == 1))
      ? (k == 0 && n <= 1 && name == "rand" ? kRndRand : k == 0 && n <= 1 && name == "srand" ? kRndSrand :
         k == 0 && n == 0 && name == "seed" ? kRndSeed : n == 0 && name == "shuffle" ? kRndShuffle :
         n == 0 && name == "shuffle!" ? kRndShuffleBang : n <= 1 && name == "sample" ? kRndSample : -1)
      : -1;
  // the methods of Set, Mutex and Monitor, to_set and eql? (mrbbc_set_send, by name)
  const bool set_send = set_send_method(name, n, k, has_blk);
  // Hash#merge! with keyword pairs and no positional argument (h.merge!(a: 1)): the pairs form the other Hash, as merge's
  const bool merge_bang_kw = !has_blk && n == 0 && k != 0 && (name == "merge!" || name == "update");
  // autoload(name, path) and autoload?(name) on any receiver: nil in a closed program (see the chain's autoload_noop branch)
  const bool autoload_noop = !has_blk && k == 0 && n != 15 && ((name == "autoload" && n == 2) || (name == "autoload?" && n <= 2));
  // Time's methods (mrbbc_time_send; time_method), when no other builtin above takes the call
  const bool time_send = !has_blk && time_method(name, n, k);
  // the child process calls (mrbbc_process_send): a Process::Status's queries on any receiver (a NoMethodError at run time
  // for another one), and on the constant Process (host_const_name) pid, last_status, wait, waitpid, wait2 and spawn, on
  // Open3 capture2, capture2e and capture3 (keywords are their options)
  const bool proc_send = !has_blk && mode == SendMode::kDirect &&
      ((n == 0 && k == 0 &&
        (name == "success?" || name == "exitstatus" || name == "exited?" || name == "signaled?" || name == "termsig" ||
         name == "stopped?" || name == "stopsig" || name == "coredump?" || name == "pid")) ||
       (host_const_is("Process") &&
        ((name == "last_status" && n == 0 && k == 0) || ((name == "wait" || name == "waitpid" || name == "wait2") && n <= 2 && k == 0) ||
         (name == "spawn" && n >= 1))) ||
       (sh.host_const_recv == "Open3" && (name == "capture2" || name == "capture2e" || name == "capture3") && n >= 1));
  // File::Stat's mtime, atime, file?, directory? and symlink? (mrbbc_stat_send), of a name the program does not define; a
  // File::Stat's size and ctime are String#size's and Time#ctime's calls, which answer it too
  const bool stat_send = !has_blk && n == 0 && k == 0 && !time_send &&
      (name == "mtime" || name == "atime" || name == "file?" || name == "directory?" || name == "symlink?" ||
       name == "dev" || name == "ino" || name == "nlink" || name == "uid" || name == "gid" || name == "mode");
  // Method#unbind, UnboundMethod#bind and bind_call (mrbbc_method_unbind, mrbbc_method_bind, mrbbc_method_bind_call),
  // when the program defines none of them
  const bool unbind_call = !has_blk && n == 0 && k == 0 && name == "unbind";
  const bool bind_call1 = !has_blk && n == 1 && k == 0 && name == "bind";
  const bool bind_call_n = n >= 1 && name == "bind_call";
  // Klass.allocate: an instance of the class with no initialize run (mrbbc_alloc, as new makes one), when the program
  // defines no allocate
  const bool allocate_call = !has_blk && n == 0 && k == 0 && name == "allocate";
  // Proc#arity, parameters and lambda?, and Method#arity and parameters (mrbbc_proc_query, from the program's parameter
  // lists: param_shapes_data)
  // Removing proc-ext also removes mruby-method. A program-defined parameters reader then needs no shape tables.
  const bool user_parameters = dispatch && name == "parameters" && sh.gems && !sh.gems->enabled("mruby-proc-ext");
  const int proc_query = (!has_blk && n == 0 && k == 0 && !user_parameters)
      ? (name == "arity" ? 0 : name == "parameters" ? 1 : name == "lambda?" ? 2 : -1) : -1;
  // Proc#curry and curry(n), by the arity of the same lists (mrbbc_curry)
  const bool curry = !dispatch && !has_blk && n <= 1 && k == 0 && name == "curry";
  // the host's objects (mrbbc_host_send): File, Dir and IO's class methods, and the standard streams' write, print, puts
  // and flush (a splat of arguments too: `@io.write(*args)`), an IO's close, closed? and rewind, and an open File's
  // flock, fsync, fileno, chmod and readline; a stream's << is mrbbc_append's
  const bool pathname_send = pathname_send_method(name, n, k, has_blk);
  const SendRow *const row = k == 0 ? send_row(name, n, has_blk) : nullptr;
  const bool host = !has_blk && k == 0 &&
      ((name == "read" && n <= 1) || (name == "write" && n >= 1) || (name == "binread" && n == 1) ||
       (name == "binwrite" && (n == 2 || n == 3)) ||
       (n == 1 && (name == "exist?" || name == "file?" || name == "directory?" || name == "executable?" || name == "readable?" || name == "writable?")) ||
       name == "puts" || name == "print" || (name == "flush" && n == 0) || (name == "binmode" && n == 0) ||
       (name == "sync=" && n == 1) || (n == 0 && (name == "close" || name == "closed?" || name == "rewind")) ||
       // an open File's flock(op), fsync, fileno, tty?, stat, lstat and chmod(mode), and readline of a File.open's IO (not Kernel#readline)
       (name == "flock" && n == 1) || (n == 0 && (name == "fsync" || name == "fileno" || name == "tty?" || name == "isatty" || name == "stat" || name == "lstat")) || (name == "chmod" && n == 1) ||
       (name == "reopen" && (n == 1 || n == 2) && mode != SendMode::kSelf) ||
       // (gets and readline of an IO, not Kernel's of ARGF), a popen's or a pipe's close_write and close_read
       (n == 0 && mode != SendMode::kSelf && (name == "readline" || name == "gets")) ||
       (n == 0 && (name == "close_write" || name == "close_read" || name == "eof?" || name == "eof" || name == "getbyte" ||
                   name == "readbyte")) ||
       (name == "readpartial" && n == 1) ||
       // a File's seek(offset[, whence]), tell and pos= with no method of the program by that name (FILE_READ_IO's own, which a
       // dispatch reaches by their ids): any other receiver raises NoMethodError in mrbbc_host_send
       (name == "seek" && (n == 1 || n == 2)) || (name == "tell" && n == 0) || (name == "pos=" && n == 1));
  // a builtin of one class at a count outside its arity (String's bytesize, Array's pop, ...): mrbbc_arity_fail raises the
  // ArgumentError for the receiver's class, and NoMethodError for any other receiver (the name has no other builtin)
  if (!dispatch && !has_blk && k == 0 && n != 15 && builtin_arity_out(name, n) && !uri && !pathname_send && core_super_name(sh, name).empty()) {
    sh.shadow.insert(name);
    c.line("(eval (call void &\"mrbbc_arity_fail\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\" (const long " + num(n) + ")))");
    return;
  }
  const bool hash_argument = k != 0 && n < 14 && hash_argument_method(name);
  if ((!hash_argument || g_module_mode) && !dispatch && row == nullptr && !is_new && !zero && !binary && !append && !push && !reflect && !reflect2 && !regex &&
      !pattern_str && !acc_fn && !host && !round_half &&
      !str1 && !str_chomp && !str_mut && !str_case_opt && !str_idx && !str_just && !encode_kw && !mod_query && !tap &&
      !eval_blk_dyn && !inst_exec_dyn && !each_with_index && !dir_foreach && !dir_glob_blk && !dir_glob_base && !each_line && !array_new_blk && !enum_pairs && !autoload_noop && !merge_kw &&
      send1_more < 0 && blk_misc < 0 && core_more < 0 && core_extra < 0 && random_fn < 0 && !merge_bang_kw && !unbind_call && !bind_call1 && !bind_call_n && !allocate_call && proc_query < 0 && !curry && send_more < 0 &&
      !weakref_getobj && !weakref_alive && !include_call && wi_kind < 0 && !with_index_enum && !with_object && !time_send && !stat_send && !proc_send && !uri && !set_send && !pathname_send)
  {
    // r.value of a ThreadRactor: the last use of that name, which is no row of the table (a program's own `value`, a method or
    // an accessor made at run time, is found before this or looked up below). Any other receiver: NoMethodError.
    if (!g_module_mode && name == "value" && n == 0 && k == 0 && !has_blk && !is_new && sh.defined.count(name) == 0 &&
        !dyn_attr_call(sh, name, n, k, has_blk) && !dyn_dm_call(sh, name, n, k, has_blk) && !method_missing_call(sh, k, has_blk) &&
        core_super_name(sh, name).empty()) {
      c.line("(eval (call void &\"mrbbc_ractor_value\" " + c.reg(a) + " " + c.reg(a) + "))");
      return;
    }
    // (a name that a define_singleton_method may have made on such an object is looked up instead)
    if (sh.unknown_const_recv == in.pc && !g_module_mode && !dyn_dm_call(sh, name, n, k, has_blk) && core_super_name(sh, name).empty()) {
      // the receiver's GETCONST raised NameError already, unless the runtime has the constant: then it refuses at run time
      c.line("(eval (call void &\"mrbbc_send_unknown_const\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\"))");
      if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
      return;
    }
    // a name the program defines nowhere, that a run-time accessor may answer (attr_* of names known at run time): the
    // receiver's lookup (mrbbc_find_send) finds the accessor, and with none the call is a NoMethodError
    // a module: another module's or a native method, looked up at run time (emit_native_call), else NoMethodError
    if (g_module_mode) native = true;
    else if (!dyn_attr_call(sh, name, n, k, has_blk) && !dyn_dm_call(sh, name, n, k, has_blk) && !method_missing_call(sh, k, has_blk) &&
             // (not another builtin's name: a socket call the runtime lacks stays refused. div is Integer's and rotate! is
             // Array's, neither of which takes keywords, so such a call is a program object's: Builder's div or
             // UserAuthToken#rotate!, through method_missing)
             !(mode == SendMode::kDirect && !is_new && method_missing_forwards(sh, n) &&
               (!mruby_builtin_name(name) || name == "div" || (name == "rotate!" && k != 0))) &&
             // MRBBC_LOWER_UNKNOWN_SENDS=1 (scripts/mrbbc-eval-units.rb discover --interp): the program of a round that has
             // not seen every string of its eval yet calls methods those strings define; the call is looked up at run time
             // (a NoMethodError) instead of refused, and the next round has the methods
             std::getenv("MRBBC_LOWER_UNKNOWN_SENDS") == nullptr &&
             // a __core__ call of a form no builtin entry has (min(n) { }): the runtime's by name, or its NoMethodError
             // (nor of a core method that only the prelude has: its __super__ method, found at run time)
             !g_in_core_call && name.rfind("__super__", 0) != 0 && core_super_name(sh, name).empty()) {
      if (splat_counts()) return;
      refuse(has_blk ? "with a block is not lowered yet" : "is not lowered yet");
    }
    dispatch = true;
  }
  // a builtin call of a name the program does not define never looks at the program's methods: no run-time accessor may
  // take that name (mrbbc_attr_dyn)
  if (!dispatch) sh.shadow.insert(name);
  if (!dispatch && !is_new && k != 0 && !first_kw && !encode_kw && !merge_kw && !merge_bang_kw && !push && !round_half && !each_line && !dir_glob_base && random_fn < 0 && !time_send && !proc_send && !uri && !bind_call_n && !hash_argument && !core_kw && core_more != kCmException) refuse("with keyword arguments is not lowered yet");
  // dig, except, slice, values_at, concat, insert and product take a splat's elements as their arguments (mrbbc_send_more's negative count)
  const bool splat_more = send_more == kXDig || send_more == kXExcept || send_more == kXSlice || send_more == kXValuesAt ||
                          send_more == kXConcat || send_more == kXInsert || send_more == kXProduct;
  // (the child process calls take a splat's elements as their arguments, its keyword hash as their options)
  if (!dispatch && n == 15 && row == nullptr && send_more != kXUnshiftSplat && !splat_more && !is_new && !include_call && !proc_send &&
      core_more < 0 && !bind_call_n && !(core_extra == kCxRegexpUnion && n == 15) &&
      !(mode == SendMode::kSelf && (name == "puts" || name == "print" || name == "warn"))) {
    if (splat_counts()) return;
    refuse("with a splat of arguments is not lowered yet");
  }
  if (!dispatch && !is_new && n == 15 && k != 0 && !proc_send && !bind_call_n && !core_kw && core_more != kCmException) refuse("with a splat and keyword arguments is not lowered yet");

  const std::string pc = std::to_string(in.pc) + sfx;
  // the block of the call is after the arguments and the keyword pairs
  const unsigned blk_reg = block_reg(a, n, k);
  const SendSite site{name, pc, a, n, k, blk_reg, has_blk, in.pc + in.len};
  const int direct_m = dispatch && mode == SendMode::kSelf ? direct_self_target(sh, c, name, n, k, has_blk)
                       : (dispatch && mode == SendMode::kDirect && !has_blk && c.recv_pc == in.pc) ? c.recv_m : -1;
  // CALL_INLINE: a straight-line callee is lowered as its body (no lookup, no call, no frame of its own)
  if (dispatch && direct_m >= 0 && mode != SendMode::kSend && !has_blk && k == 0 && n != 15 &&
      (c.esc == nullptr || !esc_blocked(*c.esc, c.pc)) && !c.fret_meth && !c.fret_acc && c.spec_name != name &&
      emit_inline_call(c, sh, direct_m, name, a, mode == SendMode::kSelf ? 0u : a, n, in)) {
    return;
  }
  const std::vector<std::pair<int, std::string>> owner_arms =
      // (a name that a row of the builtins answers, or that the prelude has a __super__ method of: a receiver of no arm's class may
      // be the core's, Array#keep_if beside the prelude's Set#keep_if)
      (dispatch && row == nullptr && core_super_name(sh, name).empty() && direct_m < 0 && c.vcall == nullptr && !esc_has_site(c) && !stk_has_site(c) &&
       !c.fret_meth && !c.fret_acc && c.spec_name != name)
          ? owner_call_arms(sh, c, mode, name, n, k, has_blk, native)
          : std::vector<std::pair<int, std::string>>{};
  if (!owner_arms.empty()) {
    const CallArgs ca = emit_call_args(c, "argv" + pc, c.reg(a), a, n, k, true);
    const std::string blk = nil_block(c, "nil" + pc);
    for (std::size_t i = 0; i < owner_arms.size(); ++i) {
      const int om = owner_arms[i].first;
      const std::string &ocls = owner_arms[i].second;
      const std::string is_a = c.fresh(), hit = c.fresh();
      c.line("(let " + is_a + " int (call int &\"mrbbc_obj_is_a_name\" " + c.reg(a) + " @\"" +
             symbol_data(sh, ocls) + "\"))");
      c.line("(let " + hit + " bool (ne int " + is_a + " (const int 0)))");
      c.line("(if " + hit + " (then");
      const std::string call = method_call(sh, om, ca.argv, c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw);  // (before the ask: EVAL_ORDER)
      c.line("  " + sret_ask(c, om, name) + call);
      c.line(") (else");
    }
    if (method_missing_forwards(sh, n)) method_missing_line(c, sh, name, c.reg(a), ca, blk, k);  // (NoMethodError without one)
    else c.line("  (eval (call void &\"mrbbc_no_method\" " + ca.argv + " @\"" + symbol_data(sh, name) + "\"))");
    for (std::size_t i = 0; i < owner_arms.size(); ++i) c.line("))");
    emit_unwind_check(c);
    return;
  }
  // VERIFIED_DIRECT: a self call that nothing binds is checked against the lookup's answer and then made direct
  if (dispatch && direct_m < 0 && mode == SendMode::kSelf && !c.no_verified && row == nullptr && core_super_name(sh, name).empty() &&
      !has_blk && k == 0 && n != 15 && c.vcall == nullptr && !esc_has_site(c) && !stk_has_site(c) &&
      !c.fret_meth && !c.fret_acc && c.spec_name != name) {
    if (const int m = predicted_self_target(sh, c, name, n); m >= 0) {
      const bool linked = g_attr_link_pick;
      const std::string done = done_label(c), found = c.fresh(), hit = c.fresh();
      const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
      emit_find_ic(c, found, c.reg(a), sym, "(const long " + num(n) + ")", "(const long 0)", ic);
      c.line("(let " + hit + " bool (eq int " + found + " (const int " + num(m) + ")))");
      c.line("(if " + hit + " (then");
      if (linked && g_attr_link_count) c.line("(eval (call void &\"mrbbc_attr_link_count\" (const int 1)))");
      const CallArgs ca = emit_call_args(c, "vargv" + pc, c.reg(a), a, n, 0, true);
      const std::string blk = nil_block(c, "vnil" + pc);
      const std::string call = method_call(sh, m, ca.argv, c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw);  // (before the ask: EVAL_ORDER)
      c.line(sret_ask(c, m, name) + call);
      if (!method_cannot_unwind(sh, m)) emit_unwind_check(c);
      c.line("(goto " + done + ")");
      c.line("))");
      if (linked && g_attr_link_count) c.line("(eval (call void &\"mrbbc_attr_link_count\" (const int 0)))");
      c.no_verified = true;
      lower_send(c, sh, in, name, a, n, k, has_blk, mode, sfx + "v", closed_blk);
      c.no_verified = false;
      c.line("(label " + done + ")");
      g_verified_sites.insert({&c.irep, in.pc});
      if (linked) g_attr_link_sites.insert({&c.irep, in.pc});
      return;
    }
  }
  const bool shared_fc = dispatch && g_shared_dispatch && g_no_ic && direct_m < 0;
  // COMPACT: the lookup, the call and what a miss does are one runtime call (emit_send_ic). A block, an array or an object
  // whose place depends on the method found is made on the heap before it, as at any site another path lowers.
  const bool compact = dispatch && compact_sends() && direct_m < 0 && n != 15 && k != 15 && !c.fret_meth && !c.fret_acc &&
                       c.spec_name != name;
  int compact_miss = 0;
  CallArgs compact_ca;
  const bool fc_const_ak = n != 15 && k != 15;
  std::string sd_id, sd_argv, sd_blk, sd_argc, sd_kw;
  IrText saved_body;
  if (dispatch) {
    const CallArgs ca = emit_call_args(c, "argv" + pc, c.reg(a), a, n, k, true);
    const std::string id = c.fresh();
    const std::string blk = ((shared_fc || compact) && !has_blk && fc_const_ak) ? "" : (has_blk ? c.reg(blk_reg) : nil_block(c, "nil" + pc));
    if (compact) {
      sd_id = id;
      sd_blk = blk;
      compact_ca = ca;
      std::swap(c.body, saved_body);
    } else if (shared_fc) {
      sh.user_call_kw = true;
      sh.find_and_call = true;
      sd_id = id;
      sd_argv = ca.argv;
      sd_blk = blk;
      sd_argc = ca.argc;
      sd_kw = ca.kw;
      std::swap(c.body, saved_body);
    } else {
      if (direct_m >= 0) {
        // (the proof of direct_static_target: the method is the one this name is, so the branches test a constant)
        c.line("(let " + id + " int (const int " + num(direct_m) + "))");
        g_direct_sites.insert({&c.irep, in.pc});
      } else if (g_no_ic) {
        if (mode == SendMode::kSend || mode == SendMode::kSelf) {
          c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_any") + "\" " + c.reg(a) + " " +
                 sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
        } else {
          c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_send_self") + "\" " + c.reg(0) + " " + c.reg(a) +
                 " " + sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
        }
      } else {
        // the finder (mrbbc_find_ic): 2 is mrbbc_find_any (send and self calls), 1 mrbbc_find_send
        // an explicit receiver's lookup also takes the caller's self (R0), which a protected method is checked against
        const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
        if (mode == SendMode::kSend || mode == SendMode::kSelf) {
          emit_find_ic(c, id, c.reg(a), sym, ca.argc, ca.kw, ic);
        } else {
          if (c.attr_insn == &in && !c.attr_used && n == 0 && k == 0 && !has_blk && mode == SendMode::kDirect && ca.argv == c.reg(a)) {
            c.attr_used = true;
            c.attr_cell = attr_site_cell(sh);
            c.attr_sendic = ic;
            emit_attr_site(c, c.attr_cell, c.reg(a), c.attr_done, c.fret_acc && c.fret_name == name && flt_inline());
          }
          c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_ic_self") + "\" " + c.reg(0) + " " + c.reg(a) +
                 " " + sym + " " + ca.argc + " " + ca.kw + " " + ic + "))");
        }
      }
      esc_send_hook(c, id, name, a, n);
      stk_send_hook(c, id, name, a, n, ca.argv);
      const VargsCall *va = std::exchange(c.vcall, nullptr);
      c.vcall_taken = va != nullptr;
      const std::set<int> *only = c.cf_insn == &in ? &c.cf_keep : nullptr;
      std::set<int> direct_only;
      if (!only && direct_m >= 0 && !native && !runtime_id(sh, name) && !g_module_mode) {
        direct_only.insert(direct_m);
        only = &direct_only;
      }
      // (FAST_ENTRY: a call without a block that fast code answered has nothing to unwind and no native method to run, so its
      // results go behind both)
      c.fe_defer = !has_blk;
      const bool shared_handled = emit_method_branches(c, sh, name, id, c.reg(a), ca.argv, blk, ca.argc, ca.kw, nullptr, "", va,
                                                       only);
      c.attr_cell.clear();
      c.fe_defer = false;
      // a native method's id is not a program method's: the hook runs it (it ignores the program's ids, as the branches above do)
      if ((native || runtime_id(sh, name) || g_module_mode) && !shared_handled) emit_native_call(c, id, c.reg(a), ca.argv, blk, ca.argc, ca.kw, k);
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else if (!(direct_m >= 0 && !native && !runtime_id(sh, name) && !g_module_mode &&
                   method_cannot_unwind(sh, direct_m))) {
        emit_unwind_check(c);
      }
      fe_place_done(c);
      const std::string neg = c.fresh();
      c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
      c.line("(if " + neg + " (then");
    }
  }
  // A builtin of a name the program does not define, called on an explicit receiver in a program that defines method_missing:
  // an instance of a plain program class does not answer it (it is no Object method), so its method_missing does
  // (mrbbc_mm_wanted); any other receiver runs the builtin below. Calls with keywords or a splat are not guarded.
  // (a self call or send too when a class has BasicObject as its superclass: its instances have no Kernel functions either,
  // mrbbc_mm_wanted_self)
  // (a dispatch site's miss runs it too: a name some other class defines, a WeakMap's size, does not make this receiver's
  // method_missing unreachable)
  const bool mm_guard = !is_new && (mode == SendMode::kDirect || mode == SendMode::kPublic || sh.basic_object || (dispatch && mode == SendMode::kSelf)) &&
                        (k == 0 || mode == SendMode::kDirect) && n != 15 && !g_module_mode && (sh.defined.count("method_missing") != 0 || sh.basic_object) &&
                        (!mruby_object_method_name(name) || kernel_method_name(name) || (sh.basic_object && !basic_object_method_name(name)));
  if (mm_guard && !compact) {
    // (the argument vector and the nil block are made before the branch: a temporary made in it is not visible in the other;
    // method_missing copies the arguments before it writes the result, so R[a] .. R[a+n] are the vector as they are)
    const CallArgs ca = emit_call_args(c, "mgargv" + pc, c.reg(a), a, n, k, true);
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "mgnil" + pc);
    const std::string w = c.fresh(), t = c.fresh();
    const bool self_only = mode != SendMode::kDirect && mode != SendMode::kPublic && !dispatch;
    // (without keywords the test and the call are one runtime call)
    c.line("(let " + w + " int (call int &\"" +
           (k == 0 ? std::string(self_only ? "mrbbc_mm_try_self" : "mrbbc_mm_try") + "\" " + c.reg(a) + " " + blk + " " + ca.argc
                   : std::string(self_only ? "mrbbc_mm_wanted_self" : "mrbbc_mm_wanted") + "\" " + c.reg(a)) +
           " @\"" + symbol_data(sh, name) + "\"))");
    c.line("(let " + t + " bool (ne int " + w + " (const int 0)))");
    c.line("(if " + t + " (then");
    if (k != 0) method_missing_line(c, sh, name, c.reg(a), ca, blk, k);
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
    c.line(") (else");
  }
  if (own_call) {
    emit_own_call();
  } else if (hash_argument) {
    // (the block moves to the register after the Hash; the call without keywords looks the method up again, and finds none)
    if (k != 15) {
      const std::string hash = emit_kw_hash(c, "hasharg" + pc, a + n + 1, k);
      if (has_blk) c.line("(copy " + vsize() + " " + c.reg(a + n + 2) + " " + c.reg(blk_reg) + ")");
      c.line("(copy " + vsize() + " " + c.reg(a + n + 1) + " " + hash + ")");
    }
    lower_send(c, sh, in, name, a, n + 1, 0, has_blk, mode, sfx + "h", closed_blk);
  } else if (is_new && !(new_blk_args && array_new_blk)) {
    if (is_compile) c.line("(eval (call void &\"mrbbc_regexp_compile_check\" " + c.reg(a) + "))");
    const auto site = sh.struct_sites.find({&c.irep, in.pc});
    if (site != sh.struct_sites.end() && !has_blk && (site->second.size() == n || site->second.size() + 1 == n || n == 15)) {
      // Struct.new of the literal members: the class, then each member's reader and writer (mrbbc_struct_member)
      // (n == 15: the members are the literal Array's, struct_names)
      c.line("(eval (call void &\"mrbbc_struct_new\" " + c.reg(a) + " " + c.reg(a) + "))");
      for (const auto &m : site->second) {
        // (in this order: EVAL_ORDER)
        const std::string iv = sym_cstr(sh, "@" + std::get<0>(m)), set = sym_cstr(sh, std::get<0>(m) + "="), get = sym_cstr(sh, std::get<0>(m));
        c.line("(eval (call void &\"mrbbc_struct_member\" " + c.reg(a) + " " + get + " " + set + " " + iv + " (const long " +
               num(std::get<1>(m)) + ") (const long " + num(std::get<2>(m)) + ")))");
      }
      struct_options();
    } else {
      emit_new(c, sh, a, n, k, pc, has_blk ? c.reg(block_reg(a, n, k)) : "");
    }
  } else if (include_call) {
    emit_send_call(c, sh, site, {"mrbbc_include", "rrvCc", name == "include" ? 0 : 1, ' ', "inc"});
  } else if (zero && code == kMNot) {
    // !: whether the value is nil or false, for every receiver of the builtin
    c.line("(if " + truthy(c, c.reg(a)) + " (then");
    store_tag(c, c.reg(a), kTagFalse);
    c.line(") (else");
    store_tag(c, c.reg(a), kTagTrue);
    c.line("))");
  } else if (zero) {
    // size and length of an Array or a String, and String#bytesize, inline (emit_ary_size); with a program's method of the name (dispatch), this is the branch
    // its lookup did not find one in, so the receiver's is the builtin
    std::string done;
    if ((code == kMSize || code == kMLength || code == kMBytesize) && ary_index_inline()) {
      done = done_label(c);
      emit_ary_size(c, c.reg(a), c.reg(a), done, code == kMBytesize);
    }
    if (code == kMUminus && word_layout() && g_value_bytes == 8 && g_pointer_bytes == 8) {
      // -x of a small integer but the least (whose negation is no small integer): 2 - w on the tagged word
      if (done.empty()) done = done_label(c);
      const std::string w = load_word(c, c.reg(a)), is = word_is_int(c, w), ok = c.fresh(), r = c.fresh(), p = c.fresh();
      c.line("(let " + ok + " bool (ne long " + w + " " + wconst(static_cast<long long>((static_cast<unsigned long long>(small_min()) << 1) | 1)) + "))");
      c.line("(if " + is + " (then (if " + ok + " (then");
      c.line("(let " + r + " long (wsub long " + wconst(2) + " " + w + "))");
      c.line("(let " + p + " (ptr long) (offset " + c.reg(a) + " 0))");
      c.line("(store long " + p + " " + r + ")");
      c.line("(goto " + done + ")))))");
    }
    if (code == kMToI && num_short()) {
      if (done.empty()) done = done_label(c);
      emit_to_i_short(c, c.reg(a), done);
    }
    c.line("(eval (call void &\"mrbbc_send0\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(code) + ")))");
    if (!done.empty()) c.line("(label " + done + ")");
    if (code == kMJoin) emit_unwind_check(c);
  } else if (row != nullptr) {
    // String#setbyte inline (emit_str_setbyte), as mrbbc_str_setbyte itself answers it
    std::string done;
    if (name == "setbyte" && !g_compact && ary_index_inline()) {
      done = done_label(c);
      emit_str_setbyte(c, c.reg(a), c.reg(a), c.reg(a + 1), c.reg(a + 2), done);
    }
    emit_send_call(c, sh, site, row->call);
    if (!done.empty()) c.line("(label " + done + ")");
  } else if (unbind_call) {
    emit_send_call(c, sh, site, {"mrbbc_method_unbind", "rr", 0, ' '});
  } else if (bind_call1) {
    emit_send_call(c, sh, site, {"mrbbc_method_bind", "rr1", 0, ' '});
  } else if (bind_call_n) {
    const CallArgs ca = emit_call_args(c, "bcargv" + pc, c.reg(a), a, n, k);
    if (k != 0) sh.user_call_kw = true;  // (the keywords go on through the program's keyword dispatcher)
    if (has_blk) {
      c.line("(eval (call void &\"mrbbc_method_bind_call_blk\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + c.reg(blk_reg) + " " + ca.kw + "))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
    } else {
      c.line("(eval (call void &\"mrbbc_method_bind_call\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + "))");
    }
    emit_unwind_check(c);
  } else if (allocate_call) {
    const std::string obj = "allocobj" + pc;
    c.add_slot(obj, kV());
    c.line("(eval (call void &\"mrbbc_alloc\" $\"" + obj + "\" " + c.reg(a) + "))");
    c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + obj + "\")");
  } else if (curry) {
    sh.param_shapes = true;
    c.line("(eval (call void &\"mrbbc_curry\" " + c.reg(a) + " " + c.reg(a) + " " + (n == 1 ? c.reg(a + 1) : nil_block(c, "curry" + pc)) +
           " @\"mrbbc_blk_shapes\" @\"mrbbc_meth_shapes\"))");
  } else if (proc_query >= 0) {
    sh.param_shapes = true;
    c.line("(eval (call void &\"mrbbc_proc_query\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(proc_query) +
           ") @\"mrbbc_blk_shapes\" @\"mrbbc_meth_shapes\"))");
  } else if (append) {
    if (c.exact_arr_pc == in.pc) emit_send_call(c, sh, site, {"mrbbc_ary_push", "r1", 0, ' '});
    else {
      // SHL_INLINE: two small integers whose shifted value is one too (nothing shifted out of the word) need no call
      std::string done;
      if (word_layout() && !g_compact) {
        const std::string w = wty();
        done = done_label(c);
        const std::string va = load_word(c, c.reg(a)), vb = load_word(c, c.reg(a + 1));
        const std::string both = c.fresh(), y = c.fresh(), g1 = c.fresh(), g2 = c.fresh(), t = c.fresh(), r = c.fresh(),
                          back = c.fresh(), ok = c.fresh(), r1 = c.fresh(), p = c.fresh();
        c.line("(let " + both + " " + w + " (and " + w + " " + va + " " + vb + "))");
        c.line("(if " + word_is_int(c, both) + " (then");
        c.line("(let " + y + " " + w + " (cshr " + w + " " + vb + " " + wconst(1) + "))");
        c.line("(let " + g1 + " bool (le.s " + w + " " + wconst(0) + " " + y + "))");
        c.line("(if " + g1 + " (then");
        c.line("(let " + g2 + " bool (lt.s " + w + " " + y + " " + wconst(g_value_bytes * 8 - 1) + "))");
        c.line("(if " + g2 + " (then");
        c.line("(let " + t + " " + w + " (wsub " + w + " " + va + " " + wconst(1) + "))");
        c.line("(let " + r + " " + w + " (wshl " + w + " " + t + " " + y + "))");
        c.line("(let " + back + " " + w + " (cshr " + w + " " + r + " " + y + "))");
        c.line("(let " + ok + " bool (eq " + w + " " + back + " " + t + "))");
        c.line("(if " + ok + " (then");
        c.line("(let " + r1 + " " + w + " (or " + w + " " + r + " " + wconst(1) + "))");
        c.line("(let " + p + " (ptr " + w + ") (offset " + c.reg(a) + " 0))");
        c.line("(store " + w + " " + p + " " + r1 + ")");
        c.line("(goto " + done + ")))))))))");
      }
      emit_send_call(c, sh, site, {"mrbbc_append", "rr1", 0, ' '});
      if (!done.empty()) c.line("(label " + done + ")");
    }
  } else if (push) {
    // (an Array the facts prove exact takes the element with no receiver test)
    const bool exact = c.exact_arr_pc == in.pc;
    auto push_one = [&](const std::string &v) {
      c.line(std::string("(eval (call void &\"") + (exact ? "mrbbc_ary_push\" " : "mrbbc_push\" " + c.reg(a) + " ") + c.reg(a) + " " + v + "))");
    };
    for (unsigned i = 1; i <= n; ++i) push_one(c.reg(a + i));
    if (k == 15) push_one(c.reg(a + n + 1));
    else if (k > 0) push_one(emit_kw_hash(c, "pushkw" + pc, a + n + 1, k));
  } else if (reflect && name == "respond_to?") {
    // respond_to?(name) of R[a] (mrbbc_respond_to: CRuby's answer, false for a private or protected method)
    emit_send_call(c, sh, site, {"mrbbc_respond_to", "rr1rw", 0, 'k'});
  } else if (reflect) {
    // is_a? and kind_of? take a class or module: the call may run the program's to_s for an error message
    // (ISA_INLINE: the test of a known class decided in place for the common receivers)
    std::string isa_done;
    if (c.cls_test.pc == in.pc) {
      isa_done = done_label(c);
      emit_class_test(c, c.cls_test, a, isa_done, !sh.basic_object);
    }
    emit_send_call(c, sh, site, {"mrbbc_reflect", "rr1c", which, 'k'});
    if (!isa_done.empty()) c.line("(label " + isa_done + ")");
  } else if (reflect2) {
    // respond_to?(name, include_all) of R[a]
    emit_send_call(c, sh, site, {"mrbbc_respond_to", "rr12w", 0, 'k'});
  } else if (str1) {
    // String#getbyte inline (emit_str_getbyte), as mrbbc_str_one's own first test answers it
    std::string done;
    if (which == kStrGetbyte && ary_index_inline()) {
      done = done_label(c);
      emit_str_getbyte(c, c.reg(a), c.reg(a), c.reg(a + 1), done);
    }
    emit_send_call(c, sh, site, {"mrbbc_str_one", "rr1c", which, ' '});
    if (!done.empty()) c.line("(label " + done + ")");
  } else if (str_chomp) {
    emit_send_call(c, sh, site, {"mrbbc_str_chomp", "rronc", which, ' '});
  } else if (str_mut) {
    emit_send_call(c, sh, site, {"mrbbc_str_mut", "rrc", which, ' '});
  } else if (str_case_opt) {
    emit_send_call(c, sh, site, {"mrbbc_str_case_opts", "rvNc", which, ' ', "case"});
  } else if (str_idx) {
    emit_send_call(c, sh, site, {"mrbbc_str_idx", "rr1npc", which, 'u'});
  } else if (str_just) {
    emit_send_call(c, sh, site, {"mrbbc_str_justify", "rr1npc", which, 'u'});
  } else if (merge_kw && k == 15) {
    // merge(**h): R[a+1] is already the keyword Hash (built by HASH and HASHCAT), so it is the other Hash
    emit_send_call(c, sh, site, {"mrbbc_hash_merge", "rr1", 0, ' '});
  } else if (merge_bang_kw) {
    // merge!(**pairs) of R[a]: the other Hash is R[a+1] (k 15), or built from the k keyword pairs at R[a+1]
    const std::string other = k == 15 ? c.reg(a + 1) : emit_kw_hash(c, "mrgbkw" + std::to_string(c.pc), a + 1, k);
    c.line("(eval (call void &\"mrbbc_hash_merge_bang\" " + c.reg(a) + " " + c.reg(a) + " " + other + "))");
  } else if (merge_kw) {
    // merge(**pairs) of R[a] with the k keyword pairs at R[a+1]
    const std::string other = emit_kw_hash(c, "mrgkw" + std::to_string(c.pc), a + 1, k);
    c.line("(eval (call void &\"mrbbc_hash_merge\" " + c.reg(a) + " " + c.reg(a) + " " + other + "))");
  } else if (encode_kw) {
    // encode([to[, from]], **opts) and encode!([to[, from]], **opts)
    std::string opts_arg;
    if (k > 0) opts_arg = emit_kw_hash(c, "encopts" + std::to_string(c.pc), a + n + 1, k);
    else opts_arg = nil_block(c, "encoptnil" + std::to_string(c.pc));
    if (n == 1) {
      c.line("(eval (call void &\"mrbbc_str_encode_opts\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
             opts_arg + " (const int " + num(name == "encode!" ? 1 : 0) + ")))");
    } else {
      const std::string nilv = nil_block(c, "encnil" + std::to_string(c.pc));
      const std::string to_r = n >= 1 ? c.reg(a + 1) : nilv;
      const std::string from_r = n >= 2 ? c.reg(a + 2) : nilv;
      c.line("(eval (call void &\"mrbbc_str_encode2\" " + c.reg(a) + " " + c.reg(a) + " " + to_r + " " + from_r + " " +
             opts_arg + " (const int " + num(name == "encode!" ? 1 : 0) + ")))");
    }
    emit_unwind_check(c);
  } else if (mod_query) {
    emit_send_call(c, sh, site, {"mrbbc_mod_query", "rr1npc", which, ' '});
  } else if (tap) {
    // tap yields R[a] to its block and gives R[a] (without a block it is LocalJumpError, as a yield without one is)
    emit_send_call(c, sh, site, {"mrbbc_tap", "rrB", 0, 'B', "tap"});
  } else if (eval_blk_dyn) {
    emit_send_call(c, sh, site, {"mrbbc_eval_blk_val", "rvCbcs", name == "class_exec" || name == "module_exec" ? kEvalClassExec : kEvalClass, 'b', "ev"});
  } else if (inst_exec_dyn) {
    emit_send_call(c, sh, site, {"mrbbc_instance_exec", "rvCb", 0, 'b', "ie"});
  } else if (regex) {
    // =~, ===, match? and match of R[a] with R[a+1] (mrbbc_regex_send). === of a program object runs its ==, so the unwind
    // check follows it, as the reflection's does.
    // Two small integers (a case of event codes) are equal when their words are; not where code size matters (--no-ic)
    std::string done;
    if (rx_which == kRxEqq && word_layout() && !g_no_ic) {
      done = done_label(c);
      const std::string w = wty(), va = load_word(c, c.reg(a)), vb = load_word(c, c.reg(a + 1)), both = c.fresh(), r = c.fresh();
      c.line("(let " + both + " " + w + " (and " + w + " " + va + " " + vb + "))");
      c.line("(if " + word_is_int(c, both) + " (then");
      c.line("(let " + r + " bool (eq " + w + " " + va + " " + vb + "))");
      c.line("(if " + r + " (then");
      store_tag(c, c.reg(a), kTagTrue);
      c.line(") (else");
      store_tag(c, c.reg(a), kTagFalse);
      c.line("))");
      c.line("(goto " + done + ")))");
    }
    // (ISA_INLINE: the === of a known class decided for the common arguments)
    if (c.cls_test.pc == in.pc && rx_which == kRxEqq) {
      if (done.empty()) done = done_label(c);
      emit_class_test(c, c.cls_test, a, done, true);
    }
    emit_send_call(c, sh, site, {"mrbbc_regex_send", "rr1c", rx_which, 'k'});
    if (!done.empty()) c.line("(label " + done + ")");
  } else if (acc_fn) {
    // No program code runs in these, so no unwind check
    emit_send_call(c, sh, site, {"mrbbc_acc_fn", "rr1nc", acc_which, ' '});
  } else if (pattern_str) {
    // the receiver is a String: the replacement and the pattern are R[a+2] and R[a+1]; no program code runs in these
    if (name == "scan") emit_send_call(c, sh, site, {"mrbbc_str_scan", "rr1", 0, ' '});
    else if (name == "split" && n == 2) emit_send_call(c, sh, site, {"mrbbc_str_split_limit", "rr12", 0, ' '});
    else if (name == "split") emit_send_call(c, sh, site, {"mrbbc_str_split", "rr1", 0, ' '});
    else emit_send_call(c, sh, site, {"mrbbc_str_sub", "rr12c", name == "gsub" ? 1 : 0, ' '});
  } else if (wi_kind >= 0 || with_index_enum) {
    // recv.map.with_index(offset) { |x, i| } and Enumerator#with_index(offset) { |x, i| }: offset is R[a+1] (nil when none)
    const int kind = wi_kind >= 0 ? wi_kind : 1;  // MRBBC_WI_EACH
    const std::string off = n == 1 ? c.reg(a + 1) : nil_block(c, "wioff" + pc);
    c.line("(eval (call void &\"mrbbc_with_index\" " + c.reg(a) + " " + c.reg(a) + " " +
           (has_blk ? c.reg(blk_reg) : nil_block(c, "wiblk" + pc)) + " " + off + " (const int " + num(kind) + ")))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (with_object) {
    c.line("(eval (call void &\"mrbbc_with_object\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           (has_blk ? c.reg(blk_reg) : nil_block(c, "woblk" + pc)) + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (each_with_index) {
    emit_send_call(c, sh, site, {"mrbbc_each_with_index", "rrb", 0, 'b'});
  } else if (send1_more >= 0) {
    emit_send_call(c, sh, site, {"mrbbc_send1_more", "rr1c", send1_more, 'u'});
  } else if (send_more >= 0) {
    // the arguments are R[a+1] .. R[a+n] (a pointer to the first; with none, R[a], not read); a splat's Array is R[a+1]
    const long nargs = send_more == kXUnshiftSplat ? 1 : n == 15 ? -1 : static_cast<long>(n);
    if (name == "prepend") {
      // a class's or module's prepend, or Array#prepend (mrbbc_send_prepend; a splat's Array is its one argument, count -1)
      c.line("(eval (call void &\"mrbbc_send_prepend\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
             num(send_more == kXUnshiftSplat ? -1 : nargs) + ")))");
    } else {
      c.line("(eval (call void &\"mrbbc_send_more\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(nargs ? a + 1 : a) +
             " (const long " + num(nargs) + ") (const int " + num(send_more) + ")))");
    }
    // inject(:sym) may call the program's operator method, and dig and values_at a Hash's default proc
    if (send_more == kXInject || send_more == kXReduce || send_more == kXDig || send_more == kXValuesAt) emit_unwind_check(c);
  } else if (random_fn >= 0) {
    // the arguments are R[a+1] .. R[a+n]; the random: pair the two registers after them (nil for none); no program code runs
    const std::string none = nil_block(c, "rndnil" + pc);
    c.line("(eval (call void &\"mrbbc_random\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) + " (const long " +
           num(n) + ") " + (k ? c.reg(a + n + 1) : none) + " " + (k ? c.reg(a + n + 2) : none) + " (const int " +
           num(random_fn) + ")))");
  } else if (core_extra >= 0) {
    // the arguments are R[a+1] .. R[a+n] (R[a] with none, not read; a splat's Array is the one argument); no program code runs
    SendSite args = site;
    if (n == 15) args.n = 1;
    emit_send_call(c, sh, args, {"mrbbc_core_extra", "rrronc", core_extra, ' '});
  } else if ((core_more == kCmException && n == 15) || core_kw) {
    // a splat or keywords: the arguments as one Array (the count -1). Exception.exception takes its keywords as a
    // positional Hash, the last argument (CRuby's is a C function of *args); an empty `**h` is no argument
    std::string args = c.reg(a + 1);
    if (k != 0) {
      const std::string slot = c.uniq();
      const unsigned kreg = a + (n == 15 ? 1 : n) + 1;
      c.add_slot(slot, kV());
      args = "$\"" + slot + "\"";
      c.line("(eval (call void &\"mrbbc_ary_new\" " + args + " (const long 0)))");
      if (n == 15) c.line("(eval (call void &\"mrbbc_ary_cat_array\" " + args + " " + c.reg(a + 1) + "))");
      for (unsigned i = 1; n != 15 && i <= n; ++i) c.line("(eval (call void &\"mrbbc_ary_push\" " + args + " " + c.reg(a + i) + "))");
      if (k == 15) {
        const std::string given = c.fresh();
        c.line("(let " + given + " bool (eq long " + kw_flag(c, k, kreg) + " (const long 1)))");
        c.line("(if " + given + " (then (eval (call void &\"mrbbc_ary_push\" " + args + " " + c.reg(kreg) + "))))");
      } else {
        c.line("(eval (call void &\"mrbbc_ary_push\" " + args + " " + emit_kw_hash(c, c.uniq(), kreg, k) + "))");
      }
    }
    c.line("(eval (call void &\"mrbbc_core_more\" " + c.reg(a) + " " + c.reg(a) + " " + (has_blk ? c.reg(blk_reg) : nil_block(c, "cmnil" + pc)) + " " +
           args + " (const long -1) (const int " + num(core_more) + ")))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
  } else if (core_more >= 0) {
    // the arguments are R[a+1] .. R[a+n] (a pointer to the first; with none, R[a], not read). exception(message) clones the
    // receiver, which runs the program's initialize_copy when it defines one: the unwind check follows it
    std::string clamp_done;
    if (core_more == kCmClamp && n == 2 && k == 0 && !has_blk && !dispatch && !g_module_mode && num_short()) {
      clamp_done = done_label(c);
      emit_clamp_short(c, c.reg(a), c.reg(a + 1), c.reg(a + 2), clamp_done);
    }
    emit_send_call(c, sh, site, {"mrbbc_core_more", "rrBonc", core_more, core_more == kCmException || core_more > kCmFilterBang ? 'U' : 'B', "cm"});
    if (!clamp_done.empty()) c.line("(label " + clamp_done + ")");
  } else if (set_send) {
    // a program's eql? and hash may run (Set membership), and synchronize yields
    emit_send_call(c, sh, site, {"mrbbc_set_send", "rvnBs", 0, 'U', "set"});
  } else if (blk_misc >= 0) {
    emit_send_call(c, sh, site, {"mrbbc_blk_misc", "rrbonc", blk_misc, 'b'});
  } else if (each_line) {
    // the separator is R[a+1] when given, the keyword pair after it (R[a] when absent: not read)
    emit_send_call(c, sh, site, {"mrbbc_each_line", "rrbonXq", 0, 'b'});
  } else if (enum_pairs) {
    emit_send_call(c, sh, site, {"mrbbc_ary_each_with_index", "rr", 0, ' '});
  } else if (array_new_blk) {
    emit_send_call(c, sh, site, {"mrbbc_array_new_blk", "rr1b", 0, 'b'});
  } else if (dir_glob_base) {
    const CallArgs ca = emit_call_args(c, "dgbargv" + pc, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_dir_glob_base\" " + c.reg(a) + " " + ca.argv + " " + c.reg(a + n + 1) + " " + c.reg(a + n + 2) +
           " " + c.reg(has_blk ? blk_reg : a) + " (const int " + std::string(has_blk ? "1" : "0") + ")))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (dir_glob_blk) {
    emit_send_call(c, sh, site, {"mrbbc_dir_glob_blk", "rvb", 0, 'b', "dg"});
  } else if (dir_foreach) {
    emit_send_call(c, sh, site, {"mrbbc_dir_foreach", "rvb", 0, 'b', "df"});
  } else if (weakref_getobj || weakref_alive) {
    emit_send_call(c, sh, site, {weakref_getobj ? "mrbbc_weakref_getobj" : "mrbbc_weakref_alive_p", "rr", 0, ' '});
  } else if (autoload_noop) {
    // Kernel#autoload and Module#autoload (and autoload?) that no program method answers: every source of a closed program is
    // compiled in, so nothing is left to load on a reference, and no constant is registered for one (autoload? is nil)
    store_tag(c, c.reg(a), kTagNil);
  } else if ((host || (mode == SendMode::kSelf && !has_blk && k == 0 && n <= 15)) && mode == SendMode::kSelf &&
             (name == "puts" || name == "print" || name == "warn")) {
    // a self call of puts, print or warn that no program method of self answers (the program defines the name on another
    // class: a $stdout wrapper's puts or a logger's warn) is Kernel's, as the self call of a name the program does not define is
    const char *fn = name == "puts" ? "mrbbc_puts" : name == "print" ? "mrbbc_kernel_print" : "mrbbc_kernel_warn";
    emit_send_call(c, sh, site, {fn, "vC", 0, 'u', "k"});
    store_tag(c, c.reg(a), kTagNil);
  } else if (uri) {
    // encode_www_form's to_s of a key or a value may be the program's: the unwind check follows. Its keyword pairs are its
    // Hash, built in a slot (as merge's) and passed as the one argument (R[a+1], the first pair's key, is free then)
    if (k != 0 && k != 15) {
      const std::string h = emit_kw_hash(c, "urikw" + pc, a + 1, k);
      c.line("(copy " + vsize() + " " + c.reg(a + 1) + " " + h + ")");
    }
    const CallArgs ca = emit_call_args(c, "uargv" + pc, c.reg(a), a, k != 0 ? 1 : n, 0);
    c.line("(eval (call void &\"mrbbc_uri_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" + symbol_data(sh, name) + "\"))");
    emit_unwind_check(c);
  } else if (pathname_send) {
    emit_send_call(c, sh, site, {"mrbbc_pathname_send", "rvCs", 0, ' ', "pn"});
  } else if (host) {
    // a stream's to_s of an argument may be the program's: the unwind check follows
    emit_send_call(c, sh, site, {"mrbbc_host_send", "rvCs", 0, 'u', "h"});
  } else if (binary) {
    emit_binop_fast(c, op, c.reg(a), c.reg(a), c.reg(a + 1));
  } else if (round_half) {
    emit_send_call(c, sh, site, {"mrbbc_round_half", "rrnoxy", 0, ' '});
  } else if (proc_send) {
    // the keyword hash after the arguments; no program code runs
    emit_send_call(c, sh, site, {"mrbbc_process_send", "rVCKs", 0, ' ', "proc"});
  } else if (stat_send) {
    emit_send_call(c, sh, site, {"mrbbc_stat_send", "rrs", 0, ' '});
  } else if (time_send) {
    emit_send_call(c, sh, site, {"mrbbc_time_send", "rVCKs", 0, ' ', "time"});
  } else if (dispatch && method_missing_forwards(sh, n) && mode != SendMode::kPublic) {
    // no method of the name: the receiver's method_missing(:name, *args) (mrbbc_method_missing), NoMethodError without one
    if (compact) compact_miss = 1;
    else {
    const CallArgs ca = emit_call_args(c, "mmargv" + pc, c.reg(a), a, n, k, false, true);
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "mmnil" + pc);
    method_missing_line(c, sh, name, c.reg(a), ca, blk, k);
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
    }
  } else if (compact) {
    compact_miss = mode == SendMode::kDirect || mode == SendMode::kSelf ? 2 : 3;
  } else if ((mode == SendMode::kDirect || mode == SendMode::kSelf) &&
             (name == "new" || !core_super_name(sh, name).empty() || core_module_method(sh, name) || ((n == 15 || k == 15) && core_method_name(name)) ||
              (!has_blk && k == 0 && n >= 1 && module_op_name(name)) ||
              (n == 15 && (name == "class_eval" || name == "module_eval" || name == "class_exec" || name == "module_exec")) ||
              (!has_blk && k == 0 && (host_class_method("File", name, n, k) || host_class_method("Dir", name, n, k) ||
                                      host_class_method("FileUtils", name, n, k))))) {
    // a core method called in a form no builtin call takes ({}.merge(a, b)): its __super__ method, or the one that the program gives
    // to Enumerable (a splat's inject(*args)), NoMethodError without one
    // (or a class method of File, Dir or FileUtils on a constant that may be the program's, see host_class_call; or a Module method
    // of a class in a program that has a method of the name elsewhere, see module_op_call)
    const CallArgs ca = emit_call_args(c, "csargv" + pc, c.reg(a), a, n, k, false, true);
    const std::string blk = has_blk ? c.reg(blk_reg) : nil_block(c, "csnil" + pc);
    sh.user_call_kw = true;
    c.line("(eval (call void &\"mrbbc_send_core\" " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw + " " +
           sym_cstr(sh, name) + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
  } else if (mode == SendMode::kDirect || mode == SendMode::kSelf) {
    emit_send_call(c, sh, site, {"mrbbc_no_method", "rs", 0, ' '});
  } else if (!core_super_name(sh, name).empty() || method_missing_forwards(sh, n)) {
    // send(:[], *args) of a core method, as above; public_send of a name the receiver's method_missing may answer
    const CallArgs ca = emit_call_args(c, "csargv" + pc, c.reg(a), a, n, k, false, true);
    const std::string blk = has_blk ? c.reg(blk_reg) : nil_block(c, "csnil" + pc);
    sh.user_call_kw = true;
    c.line("(eval (call void &\"mrbbc_send_core_named\" " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw + " " +
           sym_cstr(sh, name) + " (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ")))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
  } else {
    // a send's name no method answers: NoMethodError (public_send: a top-level def is private), or a refusal for a builtin
    emit_send_call(c, sh, site, {"mrbbc_send_fail", "rsc", mode == SendMode::kPublic ? 1 : 0, ' '});
  }
  if (compact) {
    const std::string fb = c.body.str();
    std::swap(c.body, saved_body);
    emit_send_ic(c, sd_id, mode == SendMode::kSend || mode == SendMode::kSelf ? 0 : 1, compact_miss, mode == SendMode::kPublic,
                 !mm_guard ? 0 : mode != SendMode::kDirect && mode != SendMode::kPublic && !dispatch ? 2 : 1, name, c.reg(a), compact_ca, n, k, sd_blk);
    esc_send_hook(c, sd_id, name, a, n);
    emit_send_ic_tail(c, sd_id, has_blk, c.reg(a), in.pc + in.len, fb);
    return;
  }
  if (shared_fc) {
    const std::string fb = c.body.str();
    std::swap(c.body, saved_body);
    int finder = (mode == SendMode::kSend || mode == SendMode::kSelf) ? 0 : 1;
    int fail_kind = 0;
    if (fb.find("mrbbc_no_method") != std::string::npos && fb.find('\n') == fb.size() - 1) {
      fail_kind = 2;
    } else if (fb.find("mrbbc_send_fail") != std::string::npos && fb.find('\n') == fb.size() - 1) {
      fail_kind = (mode == SendMode::kPublic) ? 6 : 4;
    }
    const int f_arg = finder | fail_kind;
    std::string call;
    bool nb_unwind = false, nb_found = false;
    if (fc_const_ak) {
      const int kw_v = k == 0 ? 0 : 1;
      const int meta = f_arg | (kw_v << 4) | (static_cast<int>(n) << 6);
      if (!has_blk) {
        sh.find_and_call_nb = true;
        // NB_UNWIND: a site whose failure the runtime raises takes the unwind flag as the result (mrbbc_find_and_call_nb)
        // instead of a call of mrbbc_unwinding after it. NB_SEND0: a fallback that is one builtin of the receiver into
        // itself (mrbbc_send0 R R m) is run by mrbbc_find_and_call_nb too, m in the meta.
        const std::string s0 = "  (eval (call void &\"mrbbc_send0\" " + c.reg(a) + " " + c.reg(a) + " (const int ";
        long send0 = -1;
        if (fail_kind == 0 && fb.compare(0, s0.size(), s0) == 0 && fb.find('\n') == fb.size() - 1 &&
            fb.compare(fb.size() - 4, 4, ")))\n") == 0) {
          const std::string digits = fb.substr(s0.size(), fb.size() - 4 - s0.size());
          if (!digits.empty() && digits.size() <= 3 && digits.find_first_not_of("0123456789") == std::string::npos)
            send0 = std::stol(digits);
        }
        const bool no_unwind_site = fail_kind != 0 && mode != SendMode::kSend && !has_blk && k == 0 && n != 15 &&
                                    send_name_cannot_unwind(sh, name);
        const bool checks = !(c.kind == Kind::Main && !c.sh.top_return) && !no_unwind_site;
        nb_unwind = (fail_kind != 0 || send0 >= 0) && checks;
        if (!nb_unwind) send0 = -1;
        // NB_FOUND: a site with other builtins to run when no method is found takes -1 for that, else the unwind flag
        nb_found = !nb_unwind && fail_kind == 0 && checks;
        const long m = meta | (nb_unwind || nb_found ? 1L << 10 : 0) | (send0 >= 0 ? (1L << 11) | (send0 << 12) : 0) |
                       (nb_found ? 1L << 12 : 0);
        if (sd_argv == c.reg(a) && !c.guard_arms.empty()) {
          call = guard_call(c, sh, m, name, c.reg(0), c.reg(a));
        } else if (sd_argv == c.reg(a)) {
          sh.find_and_call_nb4 = true;
          call = "(call int &\"mrbbc_find_and_call_nb4\" (const long " + std::to_string(m) + ") " +
                 c.reg(0) + " " + sd_argv + " " + sym_send_arg(sh, name) + ")";
        } else {
          call = "(call int &\"mrbbc_find_and_call_nb\" (const long " + std::to_string(m) + ") " +
                 c.reg(0) + " " +
                 c.reg(a) + " " + sd_argv + " " + sym_send_arg(sh, name) + ")";
        }
      } else {
        sh.find_and_call_blk = true;
        call = "(call int &\"mrbbc_find_and_call_blk\" (const long " + std::to_string(meta) + ") " + c.reg(0) + " " +
               c.reg(a) + " " + sd_argv + " " + sd_blk + " " + sym_send_arg(sh, name) + ")";
      }
    } else {
      call = "(call int &\"mrbbc_find_and_call\" (const long " + std::to_string(f_arg) + ") " + c.reg(0) + " " +
             c.reg(a) + " " + sd_argv + " " + sd_blk + " " + sym_send_arg(sh, name) + " " + sd_argc + " " + sd_kw + ")";
    }
    if (nb_unwind) {
      const std::string r = c.fresh(), p = c.fresh();
      c.line("(let " + r + " int " + call + ")");
      c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
      emit_unwind_exit(c, p);
    } else if (fail_kind != 0) {
      c.line("(eval " + call + ")");
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else if (!(mode != SendMode::kSend && k == 0 && n != 15 && send_name_cannot_unwind(sh, name)) &&
                 !(direct_m >= 0 && !native && !runtime_id(sh, name) && !g_module_mode &&
                   method_cannot_unwind(sh, direct_m))) {
        emit_unwind_check(c);
      }
    } else if (nb_found) {
      const std::string p = c.fresh(), neg = c.fresh();
      c.line("(let " + sd_id + " int " + call + ")");
      c.line("(let " + p + " bool (lt.s int (const int 0) " + sd_id + "))");
      emit_unwind_exit(c, p);
      c.line("(let " + neg + " bool (lt.s int " + sd_id + " (const int 0)))");
      c.line("(if " + neg + " (then");
      c.body << fb;
      c.line("))");
    } else {
      c.line("(let " + sd_id + " int " + call + ")");
      if (has_blk && g_shared_dispatch) {
        // one block site after both paths: a call that finds no method (a negative id) leaves no exit pending
        const std::string rest = without_last_site(c, fb), miss = c.fresh();
        c.line("(let " + miss + " bool (lt.s int " + sd_id + " (const int 0)))");
        c.line("(if " + miss + " (then");
        c.body << rest;
        c.line("))");
        if (mm_guard) c.line("))");  // (rest opens it)
        emit_block_site(c, c.reg(a), in.pc + in.len);
        return;
      }
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else if (!(direct_m >= 0 && !native && !runtime_id(sh, name) && !g_module_mode &&
                   method_cannot_unwind(sh, direct_m))) {
        emit_unwind_check(c);
      }
      const std::string neg = c.fresh();
      c.line("(let " + neg + " bool (lt.s int " + sd_id + " (const int 0)))");
      c.line("(if " + neg + " (then");
      c.body << fb;
      c.line("))");
    }
  } else if (dispatch) {
    c.line("))");
  }
  if (mm_guard) c.line("))");
}

// R[a] = R[a].send(R[a+1], R[a+2] .. R[a+n]) (send, __send__ and public_send: mode), the name first. A literal name (a
// LOADSYM or a STRING before the call) is lowered as the call of that method (lower_send, after drop_name). Any other name is
// looked up at run time among the receiver's program methods (mrbbc_find_dyn: send's lookup, or public_send's), and the method
// found is called through the program's dispatcher (mrbbc_user_call), so a site costs one lookup and one call, not a test of
// each name the program defines. With no program method, the name is tested against each builtin lower_send runs for the
// arity: the first that is the name runs its call, and no name at all is a NoMethodError (mrbbc_send_fail_dyn), or a refusal
// for a builtin name the lowering does not run. Dynamic block calls dispatch program/native methods; keywords are refused.
// A send of the family with keyword arguments (k pairs after the arguments, or a `**h` splat, k = 15): a literal name is the
// method's own call, with the arguments, the keywords and the block moved down over the name; a name known at run time (the
// first argument, or the first element of a splat of arguments, mrbbc_splat_argv_name) is the receiver's program method of
// the name (mrbbc_find_dyn: send's or public_send's lookup), called with the keyword flag (the module's mrbbc_user_call_kw).
// No builtin is tried for such a name: mrbbc_send_fail_dyn raises NotImplementedError for a builtin's name, else
// NoMethodError.
void lower_send_family_kw(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                          std::size_t idx, SendMode mode, unsigned a, unsigned n, unsigned k, bool has_blk) {
  const std::string pub = num(mode == SendMode::kPublic ? 1 : 0);
  const unsigned kregs = k == 15 ? 1 : 2 * k;
  std::string literal;
  if (n != 15 && literal_name(irep, insns, idx, a + 1, literal) && (sh.defined.count(literal) != 0 || !sh.dyn_names || mruby_builtin_name(literal))) {
    for (unsigned r = a + 2; r <= a + n + kregs + (has_blk ? 1 : 0); ++r)
      c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
    // (the site's facts are of the registers before the move: R[a+1] was the name)
    c.site_facts = nullptr;
    c.send_maybe = kTyNone;
    lower_send(c, sh, in, literal, a, n - 1, k, has_blk, mode);
    return;
  }
  const std::string slot = c.uniq();
  c.add_slot(slot, kV());
  CallArgs ca;
  std::string blk;
  if (n == 15) {
    // R[a+1] is the Array [name, args...]; the keywords follow it (a hash of their pairs, or the `**h` hash itself)
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      kw = emit_kw_hash(c, slot + "_kw", a + 2, k);
    }
    ca.kw = kw_flag(c, k, a + 2);
    ca.argv = c.fresh();
    c.line("(let " + ca.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv_name\" $\"" + slot + "\" " +
           c.reg(a) + " " + c.reg(a + 1) + " " + kw + "))");
    ca.argc = c.fresh();
    c.line("(let " + ca.argc + " long (call long &\"mrbbc_splat_name_argc\" " + c.reg(a + 1) + "))");
    blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "kwnil" + c.uniq());
  } else {
    c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
    for (unsigned r = a + 2; r <= a + n + kregs + (has_blk ? 1 : 0); ++r)
      c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
    ca = emit_call_args(c, "dynkwargv" + c.uniq(), c.reg(a), a, n - 1, k);
    blk = has_blk ? c.reg(block_reg(a, n - 1, k)) : nil_block(c, "kwnil" + c.uniq());
  }
  const std::string id = c.fresh(), missing = c.fresh();
  c.line("(let " + id + " int (call int &\"mrbbc_find_dyn\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc + " " + ca.kw +
         " (const int " + pub + ")))");
  c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
  // (no method of the program: a core method's __super__ method, else the error)
  c.line("(if " + missing + " (then (eval (call void &\"mrbbc_send_core_dyn\" " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " +
         ca.kw + " $\"" + slot + "\" (const int " + pub + ")))))");
  const std::string found = c.fresh();
  c.line("(let " + found + " bool (lt.s int (const int -1) " + id + "))");
  c.line("(if " + found + " (then (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " +
         ca.kw + "))))");
  sh.user_call_kw = true;
  if (has_blk) {
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else {
    emit_unwind_check(c);
  }
}

// ROW_DISPATCH (mrb_lower_rows.hpp): the tables predicted for the program, by constant path.
const RowTable *row_table_named(Shared &sh, const std::string &name) {
  RowState &rs = sh.rows;
  if (rs.root == nullptr) return nullptr;
  if (!rs.made) {
    rs.made = true;
    const RowPredictor run(*rs.root);
    for (const auto &[path, v] : run.tables()) {
      RowTable t;
      if (v.a->empty() || v.a->size() > kRowIndexMax) continue;
      std::map<std::vector<RowElem>, int> seen;
      for (const PV &row : *v.a) {
        std::vector<RowElem> key;
        // (a row of a program method's name and up to seven Symbols and small Integers; any other index takes the send)
        bool ok = row.k == PV::Arr && !row.a->empty() && row.a->size() <= kRowLenMax && (*row.a)[0].k == PV::Sym &&
                  sh.defined.count((*row.a)[0].s) != 0;
        for (std::size_t j = 0; ok && j < row.a->size(); ++j) {
          const PV &e = (*row.a)[j];
          if (e.k == PV::Sym && e.s.find('\0') == std::string::npos) key.push_back(RowElem{true, 0, e.s});
          else if (e.k == PV::Int && e.i >= -(1 << 20) && e.i <= (1 << 20)) key.push_back(RowElem{false, e.i, ""});
          else ok = false;
        }
        int arm = -1;
        if (ok) {
          const auto at = seen.find(key);
          if (at != seen.end()) {
            arm = at->second;
          } else if (t.arms.size() < kRowArmMax) {
            arm = static_cast<int>(t.arms.size());
            seen.emplace(key, arm);
            t.arms.push_back(key);
          }
        }
        t.arm_of.push_back(arm);
      }
      if (!t.arms.empty()) rs.tables.emplace(path, std::move(t));
    }
  }
  const RowTable *found = nullptr;
  for (const auto &[path, t] : rs.tables) {
    const bool is = path == name || (path.size() > name.size() + 2 && path.compare(path.size() - name.size() - 2, 2, "::") == 0 &&
                                     path.compare(path.size() - name.size(), name.size(), name) == 0);
    if (!is) continue;
    if (found != nullptr) return nullptr;  // (two tables of the name)
    found = &t;
  }
  return found;
}

// ROW_DISPATCH's site: `send(*TABLE[i])`, whose code is `GETCONST x TABLE; (the index to R[x+1]); GETIDX x; ARYCAT a+1 (x);
// SSEND a send`. The table of the constant, and the index's register. (A guess at the code's shape too: the guard reads
// whatever that register holds and compares the row itself.)
const RowTable *row_site(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned a,
                         unsigned &index_reg) {
  if (idx < 3 || insns[idx - 1].op != mrb::OP_ARYCAT || insns[idx - 1].args.at(0) != a + 1) return nullptr;
  const unsigned x = insns[idx - 1].args.at(0) + 1;
  if (insns[idx - 2].op != mrb::OP_GETIDX || insns[idx - 2].args.at(0) != x) return nullptr;
  for (std::size_t j = idx - 2; j-- > 0 && j + 8 > idx;) {
    const mrb::Insn &p = insns[j];
    if (p.args.empty() || p.args.at(0) != x) continue;
    if (p.op != mrb::OP_GETCONST && p.op != mrb::OP_GETMCNST) return nullptr;
    index_reg = x + 1;
    return row_table_named(sh, sym_at(irep, p.args.at(1), p.pc));
  }
  return nullptr;
}

// ROW_DISPATCH: before a splat send of a predicted row, a branch on the index to the row's arm; the arm compares the Array
// at run time with the predicted row and, when every element is the same, calls the method as `send(:name, ...)` of those
// literals would; every other index and row goes on to the send as it was. Returns the label the arms jump to when done
// ("" when the site is not one).
std::string row_dispatch(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                         std::size_t idx, SendMode mode, unsigned a) {
  if (!g_row_dispatch || g_module_mode || !word_layout() || g_no_ic || g_r2k || mode != SendMode::kSend ||
      sh.defined.count("send") != 0 || sh.defined.count("__send__") != 0)
    return "";
  unsigned ireg = 0;
  const RowTable *t = row_site(sh, irep, insns, idx, a, ireg);
  if (t == nullptr) return "";
  const unsigned regs = c.regmap != nullptr ? static_cast<unsigned>(c.regmap->size()) : c.nregs;
  std::size_t longest = 0;
  for (const auto &arm : t->arms) longest = std::max(longest, arm.size());
  if (a + longest + 1 >= regs || ireg >= regs) return "";
  const std::string w = wty(), done = done_label(c), other = done_label(c);
  std::vector<std::string> labels;
  for (std::size_t i = 0; i < t->arms.size(); ++i) labels.push_back(done_label(c));
  const std::string iw = load_word(c, c.reg(ireg)), is = c.fresh(), lo = c.fresh(), hi = c.fresh();
  const std::size_t size = t->arm_of.size();
  c.line("(let " + is + " bool " + word_is_int(c, iw) + ")");
  c.line("(if " + is + " (then");
  c.line("(let " + lo + " bool (le.s " + w + " " + wconst(1) + " " + iw + "))");
  c.line("(let " + hi + " bool (lt.s " + w + " " + iw + " " + wconst(static_cast<long long>(2 * size)) + "))");
  c.line("(if " + lo + " (then (if " + hi + " (then");
  // (the index's word is 2i+1: a tree of comparisons, runs of one arm as one leaf)
  std::vector<std::pair<std::size_t, int>> runs;  // (first index, arm)
  for (std::size_t i = 0; i < size; ++i) {
    if (runs.empty() || runs.back().second != t->arm_of[i]) runs.emplace_back(i, t->arm_of[i]);
  }
  const std::function<void(std::size_t, std::size_t)> tree = [&](std::size_t from, std::size_t to) {
    if (to - from == 1) {
      if (runs[from].second >= 0) c.line("(goto " + labels[static_cast<std::size_t>(runs[from].second)] + ")");
      else c.line("(goto " + other + ")");
      return;
    }
    const std::size_t mid = (from + to) / 2;
    const std::string less = c.fresh();
    c.line("(let " + less + " bool (lt.s " + w + " " + iw + " " + wconst(static_cast<long long>(2 * runs[mid].first + 1)) + "))");
    c.line("(if " + less + " (then");
    tree(from, mid);
    c.line(") (else");
    tree(mid, to);
    c.line("))");
  };
  tree(0, runs.size());
  c.line("))))))");
  c.line("(goto " + other + ")");
  const std::string tmp = c.uniq();
  c.add_slot(tmp, kV());
  for (std::size_t r = 0; r < t->arms.size(); ++r) {
    const std::vector<RowElem> &row = t->arms[r];
    c.line("(label " + labels[r] + ")");
    const std::string items = c.fresh();
    c.line("(let " + items + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_row_items\" " + c.reg(a + 1) + " (const long " +
           num(row.size()) + ")))");
    std::vector<std::string> words(row.size());
    std::size_t open = 0;
    for (std::size_t j = 0; j < row.size(); ++j) {
      const std::string p = c.fresh(), v = c.fresh(), eq = c.fresh();
      words[j] = v;
      c.line("(let " + p + " (ptr " + w + ") (offset " + items + " " + std::to_string(j * static_cast<std::size_t>(g_value_bytes)) + "))");
      c.line("(let " + v + " " + w + " (load " + w + " " + p + "))");
      const std::string want = row[j].sym ? sym_word(c, sh, row[j].s, "$\"" + tmp + "\"") : wconst(2 * row[j].i + 1);
      c.line("(let " + eq + " bool (eq " + w + " " + v + " " + want + "))");
      c.line("(if " + eq + " (then");
      ++open;
    }
    // (a guessed row whose call the lowering refuses, one no run may ever make, leaves the send to the code below)
    const std::streamoff mark = static_cast<std::streamoff>(c.body.tellp());
    // the literal send: its arguments in R[a+1] on, in place of the Array (every element is read before any is written)
    for (std::size_t j = 1; j < row.size(); ++j) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr " + w + ") (offset " + c.reg(a + static_cast<unsigned>(j)) + " 0))");
      c.line("(store " + w + " " + p + " " + words[j] + ")");
    }
    const RegFacts *const facts = std::exchange(c.site_facts, nullptr);
    const int maybe = std::exchange(c.send_maybe, kTyNone), fact = std::exchange(c.send_fact, kTyNone);
    emit_gem_guard(c, c.reg(a), row[0].s);
    const std::string was_name = std::exchange(c.row_name, row[0].s);
    std::vector<std::string> syms;
    for (std::size_t j = 1; j < row.size(); ++j) syms.push_back(row[j].sym ? row[j].s : "");
    std::swap(c.row_syms, syms);
    try {
      lower_send(c, sh, in, row[0].s, a, static_cast<unsigned>(row.size() - 1), 0, false, mode, "r" + std::to_string(r));
      c.line("(goto " + done + ")");
    } catch (const Refused &) {
      c.body.cut(static_cast<std::size_t>(mark), false);
    }
    std::swap(c.row_syms, syms);
    c.row_name = was_name;
    c.site_facts = facts;
    c.send_maybe = maybe;
    c.send_fact = fact;
    for (std::size_t i = 0; i < open; ++i) c.line("))");
    c.line("(goto " + other + ")");
  }
  c.line("(label " + other + ")");
  return done;
}

// ROW_ENTRY: in an entry of predicted arguments, a send of a parameter as the name, tested for the predicted Symbol: then
// the literal send, else the send as it was (label returned, "" for no such site).
std::string row_param_dispatch(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                               std::size_t idx, SendMode mode, unsigned a, unsigned n) {
  if (sh.rows.seed_irep != &irep || c.kind != Kind::Method || mode != SendMode::kSend || sh.defined.count("send") != 0 ||
      sh.defined.count("__send__") != 0)
    return "";
  const int p = row_param_send(insns, irep, idx);
  if (p < 0 || static_cast<std::size_t>(p) >= sh.rows.seed.size()) return "";
  const std::string name = sh.rows.seed[static_cast<std::size_t>(p)];
  if (name.empty() || sh.defined.count(name) == 0) return "";
  // (an entry is called only by a row's arm, with the verified Symbol in the parameter: one the body never writes needs no test)
  const bool kept = row_param_kept(insns, irep, static_cast<unsigned>(p + 1));
  const std::streamoff mark = static_cast<std::streamoff>(c.body.tellp());
  std::string done = "-";
  if (!kept) {
    done = done_label(c);
    const std::string tmp = c.uniq(), w = wty();
    c.add_slot(tmp, kV());
    const std::string got = load_word(c, c.reg(a + 1)), want = sym_word(c, sh, name, "$\"" + tmp + "\""), eq = c.fresh();
    c.line("(let " + eq + " bool (eq " + w + " " + got + " " + want + "))");
    c.line("(if " + eq + " (then");
  }
  const RegFacts *const facts = std::exchange(c.site_facts, nullptr);
  const int maybe = std::exchange(c.send_maybe, kTyNone), fact = std::exchange(c.send_fact, kTyNone);
  bool refused = false;
  try {
    emit_gem_guard(c, c.reg(a), name);
    drop_name(c, a, n, false);
    lower_send(c, sh, in, name, a, n - 1, 0, false, mode, "q" + std::to_string(idx));
  } catch (const Refused &) {
    refused = true;
  }
  c.site_facts = facts;
  c.send_maybe = maybe;
  c.send_fact = fact;
  if (refused) {  // (a predicted call the lowering refuses: the send stays as it was)
    c.body.cut(static_cast<std::size_t>(mark), false);
    return "";
  }
  if (!kept) {
    c.line("(goto " + done + ")");
    c.line("))");
  }
  return done;
}

void lower_send_family(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                       std::size_t idx, SendMode mode, const std::string &name, unsigned a, unsigned n, unsigned k,
                       bool has_blk, bool rows_done = false) {
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                  std::to_string(in.pc) + ")");
  };
  if (n == 0 && k == 0 && sh.defined.count(name) != 0) {
    // `obj.send` with nothing to send, the program defining the name (Email::Sender#send): the receiver's own method runs;
    // a receiver with none keeps the builtin, which raises for want of a name
    const std::string slot = c.uniq();
    c.add_slot(slot, kV());
    c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" $\"" + slot + "\" " + sym_str_arg(sh, name) + "))");
    const int pub = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB ? 0 : 1;
    const CallArgs ca = emit_call_args(c, "noargv" + c.uniq(), c.reg(a), a, 0, 0);
    const std::string blk = has_blk ? c.reg(block_reg(a, 0, 0)) : nil_block(c, "nnil" + c.uniq());
    const std::string id = c.fresh();
    c.line("(let " + id + " int (call int &\"mrbbc_find_no_name\" " + c.reg(a) + " $\"" + slot + "\" (const int " + num(pub) + ")))");
    c.line("(eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " +
           ca.kw + "))");
    sh.user_call_kw = true;
    if (has_blk) {
      emit_block_site(c, c.reg(a), in.pc + in.len);
    } else {
      emit_unwind_check(c);
    }
    return;
  }
  if (n == 0) refuse("with no name or keyword arguments is not lowered yet");
  // singleton_class.send(:alias_method, new, old) (singleton_alias_site): the alias of the receiver's singleton, its names R[a+2], R[a+3]
  if (n == 3 && k == 0 && !has_blk && sh.singleton_alias_sites.count({&c.irep, in.pc}) != 0) {
    c.line("(eval (call void &\"mrbbc_alias_singleton_dyn\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 2) + " " +
           c.reg(a + 3) + " @\"mrbbc_dyn_shadow\"))");
    return;
  }
  if (k != 0) {
    lower_send_family_kw(c, sh, in, irep, insns, idx, mode, a, n, k, has_blk);
    return;
  }
  std::string row_done;
  if (n != 15 && n != 0 && k == 0 && !has_blk && !rows_done && (row_done = row_param_dispatch(c, sh, in, irep, insns, idx, mode, a, n)) != "") {
    if (row_done == "-") return;  // (no test: the send is the literal one)
    lower_send_family(c, sh, in, irep, insns, idx, mode, name, a, n, k, has_blk, true);
    c.line("(label " + row_done + ")");
    return;
  }
  if (n == 15 && !has_blk && !rows_done && (row_done = row_dispatch(c, sh, in, irep, insns, idx, mode, a)) != "") {
    lower_send_family(c, sh, in, irep, insns, idx, mode, name, a, n, k, has_blk, true);
    c.line("(label " + row_done + ")");
    return;
  }
  if (n == 15) {
    // a splat (`send(*a)`, `send(name, *args)`: R[a+1] is the Array [name, args...]): the program method of the name runs with
    // the other elements (mrbbc_send_splat). With none, the builtins of no argument and of one are tried by the name and the
    // count (mrbbc_splat_shift gives both, and the first argument into R[a+1]), as a dynamic name's are; any other name is
    // mrbbc_send_fail_dyn_n's error.
    if (g_r2k) sh.user_call_kw = true;
    const int pub = mode == SendMode::kPublic ? 1 : 0;
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "snil" + c.uniq());
    const std::string done = c.fresh(), hit = c.fresh();
    c.line("(let " + done + " int (call int &\"mrbbc_send_splat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + blk +
           " (const int " + num(pub) + ")))");
    if (has_blk) {
      emit_block_site(c, c.reg(a), in.pc + in.len);
    } else {
      emit_unwind_check(c);
    }
    c.line("(let " + hit + " bool (eq int " + done + " (const int 0)))");
    c.line("(if " + hit + " (then");
    const std::string slot = c.uniq();
    c.add_slot(slot, kV());
    const std::string cnt = c.fresh();
    c.line("(let " + cnt + " long (call long &\"mrbbc_splat_shift\" $\"" + slot + "\" " + c.reg(a + 1) + " " + c.reg(a + 1) + "))");
    // (the count goes with the name: one that the builtin's method does not take is mruby's ArgumentError, CORE_ARITY)
    const std::string fail_n = "(eval (call void &\"mrbbc_send_fail_dyn_n\" " + c.reg(a) + " $\"" + slot + "\" (const int " + num(pub) +
                               ") " + cnt + "))";
    std::size_t open = 0;
    // a block passed on (`send(name, *args, &block)`): the builtins below take no block, so they run when it is nil at run time
    if (has_blk) {
      const std::string bn = c.fresh(), bt = c.fresh();
      c.line("(let " + bn + " int (call int &\"mrbbc_is_nil_value\" " + blk + "))");
      c.line("(let " + bt + " bool (ne int " + bn + " (const int 0)))");
      c.line("(if " + bt + " (then");
    }
    {
      // no argument: the runtime's table of zero-argument builtins answers by the name (mrbbc_send_zero_dyn), in place of a
      // lowered branch for each name (those cost build time at every site); the names of one argument are lowered below
      {
        const std::string is = c.fresh(), ok = c.fresh(), no = c.fresh();
        c.line("(let " + is + " bool (eq long " + cnt + " (const long 0)))");
        c.line("(if " + is + " (then");
        c.line("(let " + ok + " int (call int &\"mrbbc_send_zero_dyn\" " + c.reg(a) + " " + c.reg(a) + " $\"" + slot + "\"))");
        c.line("(let " + no + " bool (eq int " + ok + " (const int 0)))");
        c.line("(if " + no + " (then");
        c.line(fail_n);
        c.line("))");
        c.line(") (else");
        ++open;
      }
      // one argument: the runtime's by-name table of the one-argument builtins answers (mrbbc_send1_dyn); it may run the
      // program's code (an operator, a to_s), so the unwind check follows it
      {
        const std::string is = c.fresh(), ok = c.fresh(), no = c.fresh();
        c.line("(let " + is + " bool (eq long " + cnt + " (const long 1)))");
        c.line("(if " + is + " (then");
        c.line("(let " + ok + " int (call int &\"mrbbc_send1_dyn\" " + c.reg(a) + " " + c.reg(a) + " $\"" + slot + "\" " + c.reg(a + 1) + "))");
        emit_unwind_check(c);
        c.line("(let " + no + " bool (eq int " + ok + " (const int 0)))");
        c.line("(if " + no + " (then");
        c.line(fail_n);
        c.line("))");
        c.line(") (else");
        ++open;
      }
    }
    c.line(fail_n);
    for (std::size_t i = 0; i < open; ++i) c.line("))");
    if (has_blk) {
      // (the slot's address is made before the line that names it, so ") (else" comes first)
      c.line(") (else");
      // a block passed on: the builtins of no argument that take one run it (the block moves to R[a+1], where the call of a
      // block with no argument has it)
      const std::string z = c.fresh();
      c.line("(let " + z + " bool (eq long " + cnt + " (const long 0)))");
      c.line("(if " + z + " (then");
      c.line("(copy " + vsize() + " " + c.reg(a + 1) + " " + c.reg(a + 2) + ")");
      // an Array's iterators run in the runtime (mrbbc_enum_named); the other receivers' (a Hash's, a Range's, a Set's) are lowered
      const std::string ok = c.fresh(), no = c.fresh();
      c.line("(let " + ok + " int (call int &\"mrbbc_enum_named\" " + c.reg(a) + " " + c.reg(a) + " $\"" + slot + "\" " + c.reg(a + 1) + "))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
      c.line("(let " + no + " bool (eq int " + ok + " (const int 0)))");
      c.line("(if " + no + " (then");
      std::size_t inner = 0;
      for (const char *b : {"map", "each", "select", "reject"}) {
        const std::string t = c.fresh(), h = c.fresh();
        c.line("(let " + t + " int (call int &\"mrbbc_name_is\" $\"" + slot + "\" @\"" + symbol_data(sh, b) + "\"))");
        c.line("(let " + h + " bool (eq int " + t + " (const int 1)))");
        c.line("(if " + h + " (then");
        lower_send(c, sh, in, b, a, 0, 0, true, mode, c.uniq());
        c.line(") (else");
        ++inner;
      }
      c.line(fail_n);
      for (std::size_t i = 0; i < inner; ++i) c.line("))");
      c.line("))");  // (the no branch)
      c.line(") (else");
      c.line(fail_n);
      c.line("))");
      c.line("))");
    }
    c.line("))");
    return;
  }
  std::string literal;
  // (a literal name the program does not define, in a program with a define_method of a name known only at run time, is
  // looked up as a name value is: that define_method may make it)
  if (literal_name(irep, insns, idx, a + 1, literal) && (sh.defined.count(literal) != 0 || !sh.dyn_names || mruby_builtin_name(literal))) {
    emit_gem_guard(c, c.reg(a), literal);
    drop_name(c, a, n, has_blk);
    lower_send(c, sh, in, literal, a, n - 1, 0, has_blk, mode);
    return;
  }
  // A self call whose name is one of a few literal names: each branch is the direct self call of that name. Soundness:
  // the names are exhaustive (reaching_loads: every value reaching the send is a LOADSYM or STRING of a name in the
  // set, the rule bc2cpp's names_at applies, tools/bc2cpp/block_self_world.rb), so the last branch is unreachable
  // (mrbbc_send_fail_dyn). Each branch is the send of that name to self, bound by direct_static_target's proof; a name
  // the program does not define (sh.defined) keeps the lookup, as does a rebinder. Only when every name binds; else the
  // send keeps the lookup below. Off under --no-direct-static-sends, which direct_static_target needs. No block: a block
  // site is per send.
  // (an SSEND's receiver is self; a SEND's is a LOADSELF on every path)
  const bool self_call = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB;
  std::set<std::string> static_names;
  if (!has_blk && (self_call || reaching_self(irep, insns, idx, a)) &&
      reaching_names(irep, insns, idx, a + 1, static_names) && static_names.size() <= 8) {
    bool all_direct = true;
    for (const std::string &s : static_names)
      all_direct = all_direct && sh.defined.count(s) != 0 && direct_static_target(sh, c, s) >= 0;
    if (all_direct) {
      c.line("(copy " + vsize() + " " + c.reg(a) + " " + c.reg(0) + ")");
      const std::string slot = c.uniq();
      c.add_slot(slot, kV());
      c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
      std::size_t open = 0;
      for (const std::string &s : static_names) {
        const std::string t = c.fresh(), hit = c.fresh();
        c.line("(let " + t + " int (call int &\"mrbbc_name_is\" $\"" + slot + "\" @\"" + symbol_data(sh, s) + "\"))");
        c.line("(let " + hit + " bool (eq int " + t + " (const int 1)))");
        c.line("(if " + hit + " (then");
        emit_gem_guard(c, c.reg(a), s);
        drop_name(c, a, n, false);
        lower_send(c, sh, in, s, a, n - 1, 0, false, SendMode::kSelf, c.uniq());
        c.line(") (else");
        ++open;
      }
      c.line("(eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot + "\" (const int 0)))");
      for (std::size_t i = 0; i < open; ++i) c.line("))");
      return;
    }
  }
  if (has_blk) {
    const std::string slot = c.uniq();
    c.add_slot(slot, kV());
    c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
    drop_name(c, a, n, true);
    const CallArgs ca = emit_call_args(c, "dynblkargv" + c.uniq(), c.reg(a), a, n - 1, 0);
    const std::string id = c.fresh(), missing = c.fresh();
    const std::string pub = num(mode == SendMode::kPublic ? 1 : 0);
    c.line("(let " + id + " int (call int &\"mrbbc_find_dyn\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc + " " + ca.kw +
           " (const int " + pub + ")))");
    c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + missing + " (then (eval (call void &\"mrbbc_send_core_dyn\" " + c.reg(a) + " " + ca.argv + " " +
           c.reg(block_reg(a, n - 1, 0)) + " " + ca.argc + " " + ca.kw + " $\"" + slot + "\" (const int " + pub + ")))))");
    c.line("(eval (call void &\"mrbbc_user_call\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           c.reg(block_reg(a, n - 1, 0)) + " " + ca.argc + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  const std::string slot = c.uniq();
  c.add_slot(slot, kV());
  c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
  drop_name(c, a, n, false);
  // the program's methods first: the receiver's method of the name, called by its number
  const CallArgs pa = emit_call_args(c, "dynpargv" + c.uniq(), c.reg(a), a, n - 1, 0);
  const std::string pid = c.fresh(), phit = c.fresh();
  // (DYN_SEND_CELL: the site's cell keeps the last answer the runtime's table kept)
  c.line("(let " + pid + " int (call int &\"mrbbc_find_dyn_c\" " + c.reg(a) + " $\"" + slot + "\" " + pa.argc + " " + pa.kw +
         " (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ") " + send_ic(sh) + "))");
  const std::string pnil = nil_block(c, "dynpnil" + c.uniq());
  c.line("(let " + phit + " bool (lt.s int " + pid + " (const int 0)))");
  c.line("(if " + phit + " (then");
  // then the builtins of the arity (each once; a name the program defines too runs its dispatch again, which finds no
  // method of the receiver, and then its builtin)
  std::vector<std::string> cands;
  for (const char *b : {"__to_int", "__svalue", "path", "hash", "to_s", "size", "b", "bytesize", "length", "!", "inspect", "first", "join", "name", "superclass", "class", "frozen?", "freeze", "nil?", "empty?", "to_sym", "intern",
                        "to_i", "ord", "object_id", "pop", "max", "last", "begin", "end", "exclude_end?", "+", "-", "*", "/", "==", "!=", "<", "<=", ">", ">=", "**", "<<", "is_a?", "kind_of?",
                        "respond_to?", "instance_of?", "ancestors", "round", "drop", "new", "tap", "method_defined?", "const_defined?", "include?", "delete_prefix", "delete_suffix", "partition", "rpartition",
                        "casecmp", "casecmp?", "equal?", "getbyte", "start_with?", "end_with?", "chomp", "chomp!", "chop", "chop!",
                        "delete_prefix!", "delete_suffix!", "strip", "lstrip", "rstrip", "strip!", "lstrip!", "rstrip!", "downcase", "upcase", "capitalize",
                        "scrub", "swapcase", "downcase!", "upcase!", "capitalize!", "swapcase!", "byteslice", "index", "rindex", "center", "ljust", "rjust", "setbyte", "fetch", "delete",
                        "[]", "reverse", "key?", "private", "public", "protected"}) {
    if (lowered_builtin(b, n - 1)) cands.push_back(b);
  }
  // (singleton_class.send(:ruby2_keywords, name) beside a define_method of a run-time name)
  if (literal == "ruby2_keywords" && n > 1) cands.push_back(literal);
  std::size_t open = 0;
  for (const std::string &cand : cands) {
    const std::string t = c.fresh(), hit = c.fresh();
    c.line("(let " + t + " int (call int &\"mrbbc_name_is\" $\"" + slot + "\" @\"" + symbol_data(sh, cand) + "\"))");
    c.line("(let " + hit + " bool (eq int " + t + " (const int 1)))");
    c.line("(if " + hit + " (then");
    lower_send(c, sh, in, cand, a, n - 1, 0, false, mode, c.uniq());
    c.line(") (else");
    ++open;
  }
  // a name none of those is may be a run-time accessor's (attr_* of names known at run time): mrbbc_dyn_attr_find gives its
  // number, the run-time reader's or writer's
  const bool dyn = (n == 1 && sh.dyn_reader >= 0) || (n == 2 && sh.dyn_writer >= 0);
  if (dyn) {
    const CallArgs ca = emit_call_args(c, "dynargv" + c.uniq(), c.reg(a), a, n - 1, 0);
    const std::string id = c.fresh(), hit = c.fresh();
    c.line("(let " + id + " int (call int &\"mrbbc_dyn_attr_find\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc +
           " (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ")))");
    c.line("(let " + hit + " bool (eq int " + id + " (const int " + num(n == 1 ? sh.dyn_reader : sh.dyn_writer) + ")))");
    c.line("(if " + hit + " (then");
    c.line("(eval (call void &\"mrb_m" + std::to_string(n == 1 ? sh.dyn_reader : sh.dyn_writer) + "\" " + c.reg(a) + " " +
           ca.argv + " " + nil_block(c, "dynnil" + c.uniq()) + " " + ca.argc + " " + ca.kw + "))");
    c.line(") (else");
  }
  // no table has the name: a core method's __super__ method (Hash#merge of `reduce(:merge)`), else the error
  const std::string core = "(eval (call void &\"mrbbc_send_core_dyn\" " + c.reg(a) + " " + pa.argv + " " + pnil + " " + pa.argc + " " +
                           pa.kw + " $\"" + slot + "\" (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ")))";
  if ((n == 1 || n == 2) && !has_blk) {
    // a name none of the above is: the runtime's by-name tables of the builtins of no argument and of one answer
    // (mrbbc_send_zero_dyn, mrbbc_send1_dyn: `mod.send(method, module)` with method known only at run time)
    const std::string ok = c.fresh(), no = c.fresh();
    c.line("(let " + ok + " int (call int &\"" + std::string(n == 1 ? "mrbbc_send_zero_dyn" : "mrbbc_send1_dyn") + "\" " + c.reg(a) + " " +
           c.reg(a) + " $\"" + slot + "\"" + (n == 2 ? " " + c.reg(a + 2) : std::string()) + "))");
    emit_unwind_check(c);
    c.line("(let " + no + " bool (eq int " + ok + " (const int 0)))");
    c.line("(if " + no + " (then " + core + "))");
  } else {
    c.line(core);
  }
  if (dyn) c.line("))");
  for (std::size_t i = 0; i < open; ++i) c.line("))");
  emit_unwind_check(c);
  c.line(") (else");
  c.line("(eval (call void &\"mrbbc_user_call\" " + pid + " " + c.reg(a) + " " + pa.argv + " " + pnil + " " + pa.argc + "))");
  emit_unwind_check(c);
  c.line("))");
}
