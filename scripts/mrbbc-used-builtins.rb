#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-used-builtins.rb [--literal-respond-to] PROGRAM.ir [RUNTIME_DIR]: the codes of the builtins a lowered program can
# reach through the runtime's dispatchers, as a header to compile the runtime with (-include). For a dispatcher that every call of the
# program gives a constant code, MRBBC_USED_<NAME>(c) is whether c is one of those codes or of the codes the runtime's own
# sources (RUNTIME_DIR, default tests/mrbbc/runtime: mrbrt*.c and mruby_compat) pass it; mrbrt.c raises NotImplementedError
# for any other code, so the compiler drops their cases ("the builtin codes of the program" in mrbrt.c). A dispatcher
# that the program calls with a computed code gets no macro, and keeps all of its codes.
#
# By the program's symbols (its symbol table's names: what a name the program wrote can be; a name it makes at run time is
# not among them): MRBBC_USED_BY_NAME_<ID>, whether it has the name of a builtin that only a name reaches (BY_NAME in the
# runtime's sources), and MRBBC_CORE_METHODS_CUT, mrbbc_core_methods.inc's table with only those names (CORE_LISTS).
#
# --literal-respond-to: the program asks a core value respond_to? only of names it wrote, so the cut table answers; one
# made at run time (to_sym, a String) raises NotImplementedError. Without it, a program with a respond_to? links the whole table.
#
# A runtime call whose code is not a constant must be one this script knows forwards a code the dispatcher was already
# given (FORWARDS); any other aborts, so a new one is looked at before a build can drop a code it passes.

DISPATCHERS = {
  # runtime entry => [the code's argument index, macro name, the prefix of its codes in mrbrt.h]
  'mrbbc_send0' => [2, 'SEND0', 'M'],
  'mrbbc_send_more' => [4, 'SEND_MORE', 'X'],
  'mrbbc_send1_more' => [3, 'SEND1_MORE', 'S1'],
  'mrbbc_blk_misc' => [5, 'BLK_MISC', 'B'],
  'mrbbc_iter' => [3, 'ITER', 'I'],
  'mrbbc_core_more' => [5, 'CORE_MORE', 'CM'],
  'mrbbc_core_extra' => [5, 'CORE_EXTRA', 'CX'],
  'mrbbc_reflect' => [3, 'REFLECT', 'R']
}.freeze

# a dispatcher's other entries in the IR (the same arguments)
ENTRIES = { 'mrbbc_reflect_u' => 'mrbbc_reflect', 'mrbbc_flt_send0' => 'mrbbc_send0' }.freeze

# [dispatcher, the function the call is in, the code's expression]: calls that pass on a code the dispatcher (or the
# function that called this one with it) was given, so the code is already one of the dispatcher's
FORWARDS = [
  %w[mrbbc_send0 set_send0 m], # mrbbc_send0's own m (a Set's Enumerable methods)
  %w[mrbbc_send0 enumobj_send0 m], # mrbbc_send0's own m (a to_enum Enumerator's Array methods)
  %w[mrbbc_send0 cpx_send0 m], # mrbbc_send0's own m (Complex's parts)
  %w[mrbbc_send0 rat_send0 m], # mrbbc_send0's own m (Rational's parts)
  %w[mrbbc_send0 send0_more m], # mrbbc_send0's own m (compact of an Enumerator or a Range)
  %w[mrbbc_send0 mrbbc_flt_send0 m], # mrbbc_flt_send0's own m (FLT_CONV: the IR's entry for an unboxed Float)
  %w[mrbbc_send_more mrbbc_send_more which],
  %w[mrbbc_send_more send_more_rest which], # mrbbc_send_more's own which (the general body behind its short way)
  %w[mrbbc_send1_more mrbbc_send1_more which],
  %w[mrbbc_blk_misc mrbbc_blk_misc which],
  %w[mrbbc_iter mrbbc_iter method],
  %w[mrbbc_iter iter_slow method], # mrbbc_iter's own method (the general body behind its Array/Set#each fast path)
  %w[mrbbc_core_more mrbbc_core_more which],
  %w[mrbbc_reflect mrbbc_reflect_u which]
].freeze

# The argument texts of the call that starts with its open parenthesis at s[i]: split at the top-level commas (C) or
# spaces (IR); the index after the closing parenthesis.
def split_args(s, i, sep)
  depth = 0
  args = []
  cur = +''
  j = i + 1
  while j < s.size
    c = s[j]
    if '([{'.include?(c)
      depth += 1
    elsif ')]}'.include?(c)
      break if depth.zero?

      depth -= 1
    end
    if depth.zero? && (sep == ',' ? c == ',' : c =~ /\s/)
      args << cur.strip unless cur.strip.empty?
      cur = +''
    else
      cur << c
    end
    j += 1
  end
  args << cur.strip unless cur.strip.empty?
  [args, j + 1]
end

force_literal = !ARGV.delete('--literal-respond-to').nil?
no_literal = !ARGV.delete('--no-literal-respond-to').nil?
abort "usage: #{$PROGRAM_NAME} [--literal-respond-to|--no-literal-respond-to] PROGRAM.ir [RUNTIME_DIR]" unless [1, 2].include?(ARGV.size)
ir = File.binread(ARGV[0]) # (split_args reads it a character at a time, which UTF-8 makes slow)
rt = ARGV[1] || File.expand_path('../tests/mrbbc/runtime', __dir__)

used = Hash.new { |h, k| h[k] = [] }
dynamic = {}
# The shared sends of --shared-dispatch: mrbbc_find_and_call_nb falls back to mrbbc_send0 of the code in its meta (bits 12 on,
# when bit 11 is set). The metas are the constants the calls pass it and _nb4, and those of _guard's rows (mrbbc_garms).
SHARED_SEND = /\Amrbbc_find_and_call_nb4?\z/
ir_for_scan = ir.gsub(/^\(function "mrbbc_find_and_call_(?:nb4?|guard)" .*?(?=^\(function |\z)/m) do |body|
  body.sub(/\(let (%\d+) long \(cshr long %0 \(const int 12\)\)\)\s*\(eval \(call void &"mrbbc_send0" %2 %2 \1\)\)/, '')
      .sub('&"mrbbc_find_and_call_nb" %0 %1 %2 %2 %3)', '&"nb" )').sub(/&"mrbbc_find_and_call_nb" %7 %1 %2 %2 %18\)/, '&"nb" )')
end
note_meta = ->(m) { used['mrbbc_send0'] << (m >> 12) if (m & 2048) != 0 }
# The bytes of a (data NAME ... (string "...")) of the IR
def ir_data(ir, name)
  text = ir[/^\(data "#{name}" .*?\(string "((?:[^"\\]|\\.)*)"\)/m, 1] or return nil
  text.gsub(/\\([0-7]{1,3}|.)/mn) do
    e = Regexp.last_match(1)
    e =~ /\A[0-7]/ ? e.to_i(8).chr : { 'n' => "\n", 't' => "\t", 'r' => "\r" }.fetch(e, e)
  end
end
if (rows = ir_data(ir, 'mrbbc_garms'))
  gmetas = ir_data(ir, 'mrbbc_gmetas')
  # Compact format (with mrbbc_gmetas): 3-byte header (meta_idx:5 | (count-1):3, selector u16 LE) or 8-byte escape
  # header (0xff, meta u32 LE, selector u16 LE, count u8). Legacy format: 7-byte header (meta u32, selector u16, count u8).
  i = 0
  while i < rows.bytesize
    if gmetas
      break if rows.bytesize - i < 3
      tag = rows.getbyte(i)
      if tag == 0xff
        break if rows.bytesize - i < 8
        _, meta, _, count = rows.byteslice(i, 8).unpack('CVvC')
        i += 8
      else
        meta_idx = tag & 0x1f
        count = (tag >> 5) + 1
        meta_bytes = gmetas.byteslice(meta_idx * 4, 4)
        abort "#{ARGV[0]}: mrbbc_gmetas index #{meta_idx} out of range" unless meta_bytes && meta_bytes.bytesize == 4
        meta = meta_bytes.unpack1('V')
        i += 3
      end
    else
      break if rows.bytesize - i < 7
      meta, _, count = rows.byteslice(i, 7).unpack('VvC')
      i += 7
    end
    note_meta.call(meta)
    count.times do
      arm_flag = rows.byteslice(i + 2, 2)
      abort "#{ARGV[0]}: mrbbc_garms truncated arm at #{i}/#{rows.bytesize}" unless arm_flag && arm_flag.bytesize == 2
      i += arm_flag.unpack1('v') >= 0x8000 ? 6 : 4
    end
  end
  abort "#{ARGV[0]}: mrbbc_garms is not whole rows (#{i} of #{rows.bytesize} bytes)" unless [i, i + 1].include?(rows.bytesize)
end
ir_for_scan.scan(/\(call \S+ &"(mrbbc_[a-z0-9_]+)" /) do
  name = Regexp.last_match(1)
  if name.match?(SHARED_SEND)
    args, = split_args(ir_for_scan, Regexp.last_match.begin(0), ' ')
    if args[3] =~ /\A\(const (?:int|long) (-?\d+)\)\z/
      note_meta.call(Regexp.last_match(1).to_i)
    else
      dynamic['mrbbc_send0'] = true
    end
    next
  end
  at = Regexp.last_match.begin(0)
  name = ENTRIES.fetch(name, name)
  next unless DISPATCHERS.key?(name)

  args, = split_args(ir_for_scan, at, ' ')
  arg = args[DISPATCHERS[name][0] + 3] # after call, the type and the callee
  if arg =~ /\A\(const (?:int|long) (-?\d+)\)\z/
    used[name] << Regexp.last_match(1).to_i
  else
    dynamic[name] = true
  end
end
(DISPATCHERS.keys + ENTRIES.keys).each do |name|
  abort "#{ARGV[0]}: #{name} is taken as a value" if ir.scan(/&"#{name}"/).size != ir.scan(/\(call \S+ &"#{name}" /).size
end
# the symbols of the program: a Symbol block (&:name) of a zero-argument builtin is mrbbc_send0 by its name (yield_symbol)
symbols = ir.scan(/\(data "mrbbc_sym\d+" .*?\(string "(.*?)\\000"\)\)/).flatten
# (--sym-ids: the names are one blob, each ended by a NUL)
ir.scan(/\(data "mrbbc_symblob" .*?\(string "(.*?)"\)\)/) { |blob,| symbols.concat(blob.split('\\000')) }

srcs = Dir["#{rt}/mrbrt*.c"] + Dir["#{rt}/mruby_compat/*.{h,cpp}"]
abort "#{rt}: no runtime sources" if srcs.empty?
by_name = Hash.new(false)
srcs.sort.each do |path|
  text = File.read(path)
  text.scan(/\bBY_NAME\(\w+, (\w+), "([^"]+)"\)/) { |id, n| by_name[id] ||= (n.split('::') - symbols).empty? }
  lines = text.lines
  func_at = [] # the top-level function each line is in
  cur = nil
  lines.each_with_index do |l, k|
    head = l.match(/\A(?:static\s+|inline\s+|RT_SHARED\s+|RT_ABSENT\s+)*[A-Za-z_][\w\s*]*?\b(\w+)\(/)
    cur = head[1] if head && l !~ /;\s*\z/
    func_at[k] = cur
  end
  DISPATCHERS.each do |name, (pos, _)|
    text.to_enum(:scan, /\b#{name}\(/).map { Regexp.last_match }.each do |m|
      line = text[0, m.begin(0)].count("\n")
      next if lines[line] =~ /\A(?:void|int) #{name}\(/ || lines[line] =~ /\A\s*(?:\/\*|\*)/ # its definition, a comment

      args, = split_args(text, m.end(0) - 1, ',')
      next if args.size <= pos # a declaration's parameter list

      code = args[pos]
      fn = func_at[line]
      if code =~ /\A[A-Z][A-Z0-9_]*\z/
        used[name] << code
      elsif code =~ /\A[^?]*\?\s*([A-Z][A-Z0-9_]*)\s*:\s*([A-Z][A-Z0-9_]*)\z/
        used[name].push(Regexp.last_match(1), Regexp.last_match(2))
      elsif name == 'mrbbc_send0' && ((fn == 'yield_symbol' && code == 'method') || (fn == 'mrbbc_send_zero_dyn' && code == 'code'))
        # the Symbol block table (also a send of a name known at run time, mrbbc_send_zero_dyn): the names the program has as symbols
        used[name] << 'MRBBC_M_SIZE' if fn == 'mrbbc_send_zero_dyn' && symbols.include?('count')
        used[name] << 'MRBBC_M_CLONE' if fn == 'mrbbc_send_zero_dyn' && symbols.include?('clone')
        table = text[/sym_methods\[\] = \{(.*?)\};/m, 1] or abort "#{path}: no sym_methods table in yield_symbol"
        table.scan(/\{"([^"]+)", (MRBBC_M_\w+)\}/) { |n, c| used[name] << c if symbols.include?(n) }
      elsif (%w[mrbbc_send1_dyn named_more_call].include?(fn) && code =~ /\A(\w+)\[t\]\.which\z/) || (fn == 'enum_super' && code =~ /\A(iters)\[k\]\.kind\z/)
        # a by-name table of mrbbc_send1_dyn or named_more_call (a send, an inject or an alias of a name known at run time)
        # or of a super to Enumerable: the names the program has as symbols
        table = text[/\b#{Regexp.last_match(1)}\[\] = \{(.*?)\};/m, 1] or abort "#{path}: no #{Regexp.last_match(1)} table in #{fn}"
        table.scan(/\{"([^"]+)", (MRBBC_\w+)\}/) { |n, c| used[name] << c if symbols.include?(n) }
      elsif FORWARDS.include?([name, fn, code])
        next
      else
        abort "#{path}:#{line + 1}: #{name} is passed the code #{code} in #{fn}: list it in FORWARDS if it is one the " \
              'dispatcher was given'
      end
    end
  end
end

puts "/* the builtin codes of #{File.basename(ARGV[0])} (scripts/mrbbc-used-builtins.rb) */"
header = File.read(File.join(rt, 'mrbrt.h')).gsub(%r{/\*.*?\*/}m, '')
sources = Dir[File.join(rt, '*.{c,h}')].map { |f| File.binread(f) }.join
# the codes the runtime's sources compare or do arithmetic with, found in two passes over the sources (a match of each
# code against them took 1.6 of this script's 1.9 s)
ranged = {}
sources.scan(/(?:[<>+]|[<>]=| -) ?(MRBBC_\w+)\b/) { |c,| ranged[c] = true }
sources.scan(/\b(MRBBC_\w+) ?(?:[<>+]| - )/) { |c,| ranged[c] = true }
# cycle without a block is an Enumerator the runtime makes, which runs cycle by its name later (enum_cycle)
cycle_code = header[/enum \w+ \{\s*(MRBBC_CM_\w+\s*,.*?)\}/m, 1].to_s.split(',').map(&:strip).index('MRBBC_CM_CYCLE')
by_name['CYCLE'] ||= dynamic['mrbbc_core_more'] || used['mrbbc_core_more'].include?(cycle_code)
DISPATCHERS.each do |name, (_, macro, prefix)|
  next if dynamic[name]

  codes = used[name].uniq.sort_by(&:to_s)
  body = codes.empty? ? '0' : codes.map { |c| "(c) == #{c}" }.join(' || ')
  puts "#define MRBBC_USED_#{macro}(c) (#{body})"
  # the other codes (MRBBC_UNUSED_CODE in mrbrt.h), but for one the runtime's sources take the place of (`m >= MRBBC_M_CHR`)
  names = header[/enum \w+ \{\s*(MRBBC_#{prefix}_\w+\s*,.*?)\}/m, 1].to_s.split(',').map(&:strip).reject(&:empty?)
  abort "mrbrt.h: no enum of the codes MRBBC_#{prefix}_* of #{name}, or one with values" if names.empty? || names.any? { |n| n !~ /\AMRBBC_#{prefix}_\w+\z/ }
  names.each_with_index do |code, n|
    next if codes.include?(code) || codes.include?(n.to_s) || codes.include?(n)
    next if ranged[code]

    puts "#define #{code} MRBBC_UNUSED_CODE(#{code.delete_prefix('MRBBC_')}, #{n})"
  end
end

pow_used = ir.include?('"**\\000"')
mod_used = ir.include?('"%\\000"')
ir.scan(/\(call \S+ &"mrbbc_binop(?:_at)?" /) do
  args, = split_args(ir, Regexp.last_match.begin(0), ' ')
  op_arg = args[3]
  if op_arg !~ /\A\(const (?:int|long) (-?\d+)\)\z/
    pow_used = true
    mod_used = true
    break
  end
  code = Regexp.last_match(1).to_i
  pow_used = true if code == 10
  mod_used = true if code == 11
end
puts "#define MRBBC_USED_POW #{pow_used ? 1 : 0}"
puts "#define MRBBC_USED_MOD #{mod_used ? 1 : 0}"
cpx_methods = %w[MRBBC_M_REAL MRBBC_M_IMAG MRBBC_M_CONJ MRBBC_M_ARG MRBBC_M_ABS2 MRBBC_M_RECT MRBBC_M_POLAR MRBBC_M_REAL_P]
cpx_used = dynamic['mrbbc_send0'] ||
           !(used['mrbbc_send0'] & cpx_methods).empty? ||
           ir.include?('"Complex\\000"') ||
           ir.include?('"to_c\\000"') ||
           ir.include?('"i\\000"') ||
           ir.include?('"mrbbc_kernel_complex"') ||
           ir.include?('MRBBC_X_CPX_')
time_used = ir.include?('"Time\\000"') ||
            ir.include?('"mrbbc_time_send"') ||
            ir.include?('"mtime\\000"') ||
            ir.include?('"atime\\000"') ||
            ir.include?('"ctime\\000"') ||
            ir.include?('"birthtime\\000"')
puts "#define MRBBC_USED_COMPLEX #{cpx_used ? 1 : 0}"
puts "#define MRBBC_USED_TIME #{time_used ? 1 : 0}"
# mrbrt.c's ENUM_MIXIN and ENUM_CONST
puts "#define MRBBC_USED_ENUM_MIXIN #{ir.include?('"mrbbc_enum_wrap') ? 1 : 0}"
puts "#define MRBBC_USED_ENUM_CONST #{ir.include?('"Enumerator\\000"') ? 1 : 0}"
# mrbrt.c's CORE_ARITY table (mrbbc_core_arity.inc) answers a builtin called with a count known only at run time: a splat
# and a send of a computed name. A program with neither links none of it.
puts '#define MRBBC_NO_CORE_ARITY 1' unless ir =~ /&"mrbbc_(?:send_fail_n|send_fail_dyn_n|send_fail_dyn|send_core\w*|find_dyn\w*|send_splat\w*)"/
puts '#define MRBBC_USED_BY_NAME 1'
by_name.sort.each { |id, kept| puts "#define MRBBC_USED_BY_NAME_#{id} #{kept ? 1 : 0}" }
# mrbbc_core_methods.inc's table, each list cut down to the program's symbols (a class keeps its line and its ancestors).
# Not for a program that asks by a name that may be made at run time: it links the whole table, which answers every name.
# With --literal-respond-to, respond_to? is no such question: MRBBC_LITERAL_RESPOND_TO has it refuse a name that is not in
# the program's symbol table (which the IR must have, --sym-ids).
respond_code = File.read(File.join(rt, 'mrbrt.h'))[/enum mrbbc_reflection \{(.*?)\}/m, 1].to_s.split(',').map(&:strip).index('MRBBC_R_RESPOND_TO')
# (`classes.flat_map(&:instance_methods)`: the name goes to the runtime as a Symbol, and its answer is the whole table's.)
instance_names = %w[instance_methods public_instance_methods private_instance_methods protected_instance_methods]
has_symtab = ir.include?('&"mrbbc_symtab_init')
literal_respond_to = !no_literal && (force_literal || has_symtab)
whole = !(instance_names & symbols).empty? || ir =~ /\(call \S+ &"mrbbc_(?:mod_query|send_fail_dyn|find_no_name)(?:_u)?" / ||
        (!literal_respond_to && (ir =~ /\(call \S+ &"mrbbc_respond_to(?:_u)?" / || by_name['RESPOND_TO'] ||
                                 dynamic['mrbbc_reflect'] || used['mrbbc_reflect'].include?(respond_code)))
lists = File.join(rt, 'mrbbc_core_methods.inc')
if File.exist?(lists) && !whole
  rows = File.read(lists).scan(/^    "([^"\\ ]+)\\0"\n    "(.*?)\\0"\n    "(.*?)\\0"\n    "(.*?)\\0"$/)
  abort "#{lists}: no lines" if rows.empty?
  if literal_respond_to
    abort "#{ARGV[0]}: --literal-respond-to needs the symbol table of --sym-ids" unless has_symtab
    puts '#define MRBBC_LITERAL_RESPOND_TO 1'
  end
  cut = ->(names) { (names.split & symbols).map { |n| "#{n} " }.join }
  # the tables of the core methods' names and parameter lists, cut the same way (and to the names the runtime asks of itself)
  asked = symbols + %w[== <=> call coerce each eql? hash initialize new to_a to_ary to_h to_hash to_i to_int to_path to_proc to_s to_str]
  { 'mrbbc_respond_names.inc' => 'RESPOND_NAMES', 'mrbbc_core_shapes.inc' => 'CORE_SHAPES' }.each do |file, macro|
    text = File.read(File.join(rt, file)).gsub(%r{/\*.*?\*/}m, '')
    text = text.gsub(/^(static const char \*const \w+\[\] = \{)([^{}]*)NULL\};/) do
      head, items = $1, $2.scan(/"((?:[^"\\]|\\.)*)"/).flatten
      abort "#{file}: an odd name" if items.any? { |n| n.include?('\\') }
      entries = macro == 'CORE_SHAPES' ? items.each_slice(2).to_a : items.map { |n| [n] }
      "#{head}#{entries.select { |n,| asked.include?(n) }.flatten.map { |n| "\"#{n}\", " }.join}NULL};"
    end
    puts "#define MRBBC_#{macro}_CUT #{text.split("\n").map(&:strip).join(' ')}"
  end
  puts "#define MRBBC_CORE_METHODS_CUT #{rows.map { |cls, own, up, undefined| "\"#{cls}\\0 #{cut.(own)}\\0#{up}\\0 #{cut.(undefined)}\\0\"" }.join(' ')}"
end
