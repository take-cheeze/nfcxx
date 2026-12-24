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
  # runtime entry => [the code's argument index, macro name]
  'mrbbc_send0' => [2, 'SEND0'],
  'mrbbc_send_more' => [4, 'SEND_MORE'],
  'mrbbc_send1_more' => [3, 'SEND1_MORE'],
  'mrbbc_blk_misc' => [5, 'BLK_MISC'],
  'mrbbc_iter' => [3, 'ITER'],
  'mrbbc_core_more' => [5, 'CORE_MORE'],
  'mrbbc_core_extra' => [5, 'CORE_EXTRA'],
  'mrbbc_reflect' => [3, 'REFLECT']
}.freeze

# a dispatcher's other entries in the IR (the same arguments)
ENTRIES = { 'mrbbc_reflect_u' => 'mrbbc_reflect' }.freeze

# [dispatcher, the function the call is in, the code's expression]: calls that pass on a code the dispatcher (or the
# function that called this one with it) was given, so the code is already one of the dispatcher's
FORWARDS = [
  %w[mrbbc_send0 set_send0 m], # mrbbc_send0's own m (a Set's Enumerable methods)
  %w[mrbbc_send0 enumobj_send0 m], # mrbbc_send0's own m (a to_enum Enumerator's Array methods)
  %w[mrbbc_send0 cpx_send0 m], # mrbbc_send0's own m (Complex's parts)
  %w[mrbbc_send0 rat_send0 m], # mrbbc_send0's own m (Rational's parts)
  %w[mrbbc_send_more mrbbc_send_more which],
  %w[mrbbc_send1_more mrbbc_send1_more which],
  %w[mrbbc_blk_misc mrbbc_blk_misc which],
  %w[mrbbc_iter mrbbc_iter method],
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

literal_respond_to = !ARGV.delete('--literal-respond-to').nil?
abort "usage: #{$PROGRAM_NAME} [--literal-respond-to] PROGRAM.ir [RUNTIME_DIR]" unless [1, 2].include?(ARGV.size)
ir = File.binread(ARGV[0]) # (split_args reads it a character at a time, which UTF-8 makes slow)
rt = ARGV[1] || File.expand_path('../tests/mrbbc/runtime', __dir__)

used = Hash.new { |h, k| h[k] = [] }
dynamic = {}
nb_send0_forward = /\(function "mrbbc_find_and_call_nb" .*?\(let %19 long \(cshr long %0 \(const int 12\)\)\)\s*\(eval \(call void &"mrbbc_send0" %2 %2 %19\)\)/m
ir_for_scan = ir.sub(nb_send0_forward) { |m| m.sub('(call void &"mrbbc_send0" %2 %2 %19)', '(nop)') }
ir_for_scan.scan(/\(call \S+ &"(mrbbc_[a-z0-9_]+)" /) do
  name = Regexp.last_match(1)
  if name == 'mrbbc_find_and_call_nb' && ir_for_scan != ir
    args, = split_args(ir_for_scan, Regexp.last_match.begin(0), ' ')
    meta = args[3]
    if meta =~ /\A\(const (?:int|long) (-?\d+)\)\z/
      m = Regexp.last_match(1).to_i
      used['mrbbc_send0'] << (m >> 12) if (m & 2048) != 0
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
  text.scan(/\bBY_NAME\(\w+, (\w+), "([^"]+)"\)/) { |id, n| by_name[id] ||= symbols.include?(n) }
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
      elsif fn == 'mrbbc_send1_dyn' && code =~ /\A(\w+)\[t\]\.which\z/
        # a by-name table of mrbbc_send1_dyn (a send, an inject or an alias of a name known at run time): the names the
        # program has as symbols
        table = text[/\b#{Regexp.last_match(1)}\[\] = \{(.*?)\};/m, 1] or abort "#{path}: no #{Regexp.last_match(1)} table in mrbbc_send1_dyn"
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
DISPATCHERS.each do |name, (_, macro)|
  next if dynamic[name]

  codes = used[name].uniq.sort_by(&:to_s)
  body = codes.empty? ? '0' : codes.map { |c| "(c) == #{c}" }.join(' || ')
  puts "#define MRBBC_USED_#{macro}(c) (#{body})"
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
puts '#define MRBBC_USED_BY_NAME 1'
by_name.sort.each { |id, kept| puts "#define MRBBC_USED_BY_NAME_#{id} #{kept ? 1 : 0}" }
# mrbbc_core_methods.inc's table, each list cut down to the program's symbols (a class keeps its line and its ancestors).
# Not for a program that asks by a name that may be made at run time: it links the whole table, which answers every name.
# With --literal-respond-to, respond_to? is no such question: MRBBC_LITERAL_RESPOND_TO has it refuse a name that is not in
# the program's symbol table (which the IR must have, --sym-ids).
respond_code = File.read(File.join(rt, 'mrbrt.h'))[/enum mrbbc_reflection \{(.*?)\}/m, 1].to_s.split(',').map(&:strip).index('MRBBC_R_RESPOND_TO')
whole = ir =~ /\(call \S+ &"mrbbc_(?:mod_query|send_fail_dyn|find_no_name)(?:_u)?" / ||
        (!literal_respond_to && (ir =~ /\(call \S+ &"mrbbc_respond_to(?:_u)?" / || by_name['RESPOND_TO'] ||
                                 dynamic['mrbbc_reflect'] || used['mrbbc_reflect'].include?(respond_code)))
lists = File.join(rt, 'mrbbc_core_methods.inc')
if File.exist?(lists) && !whole
  rows = File.read(lists).scan(/^    "([^"\\ ]+)\\0"\n    "(.*?)\\0"\n    "(.*?)\\0"\n    "(.*?)\\0"$/)
  abort "#{lists}: no lines" if rows.empty?
  if literal_respond_to
    abort "#{ARGV[0]}: --literal-respond-to needs the symbol table of --sym-ids" unless ir.include?('&"mrbbc_symtab_init')
    puts '#define MRBBC_LITERAL_RESPOND_TO 1'
  end
  cut = ->(names) { (names.split & symbols).map { |n| "#{n} " }.join }
  puts "#define MRBBC_CORE_METHODS_CUT #{rows.map { |cls, own, up, undefined| "\"#{cls}\\0 #{cut.(own)}\\0#{up}\\0 #{cut.(undefined)}\\0\"" }.join(' ')}"
end
