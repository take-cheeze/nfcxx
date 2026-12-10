#!/usr/bin/env ruby
# frozen_string_literal: true

# COLD_COMPACT's cold method list (tools/bc2cpp/cold_compact.rb) from an `nfcxx --profile-ir` run of the compiled code,
# instead of COLD_PROFILE's own call counters (scripts/bc2cpp/cold_profile.rb).
#
# Usage: ruby scripts/bc2cpp/cold_list_from_ir.rb [--max-calls N] [--max-ir N] [--why KEY] OUT CG SOURCE...
#   OUT     the list to write (the world's sig/bc2cpp/cold_methods.txt, or a file for BC2CPP_COLD_LIST).
#   CG      the callgrind-format file the profiled program wrote (NFCXX_PROFILE_IR=...); several runs: give the CG
#           files comma-separated and their counts add up.
#   SOURCE  the generated sources the profiled program was built from, exactly (files or directories, searched for
#           *.cpp, *.cxx, *.h): every method they compile is a candidate, so one the run never entered, which has no
#           line in the CG at all, is cold too.
#   --max-calls N  a method entered and called at most N times is cold too (default 0: only a method that never ran).
#   --max-ir N     a method whose body retired at most N instructions in all is cold too (default: not used).
#   --why KEY      print to stderr each cost the method KEY (`Owner#name`) is given, with its function, file and line.
#
# What a method is: each `// Owner#name (compiled from irep ...)` header bc2cpp prints opens a method's region, which
# runs over the functions that follow it whose names carry the method's C++ name (its `_impl`, the specialized entry,
# the cfunc wrapper, its block bodies) and ends at any other function or the next header. The key is `Owner#name`, the
# list's key (COLD_PROFILE's and COLD_COMPACT's).
#
# What the CG says about a method:
# - ran: some instruction on a line of its region retired, in whatever function (nfcxx inlines: a body inlined into
#   another method's `_impl` has no `fn=` of its own, but its instructions keep their lines). A function's first cost
#   line is not read for its line, since nfcxx gives a function's first instructions the line of the code before it,
#   which can be another method's; that line, and lines in no region (a runtime helper inlined into it), count for
#   the method whose function (`_impl`, wrapper, a lambda in them) it is. Nor are lines read in a lambda that takes
#   parameters, or lines that open or close a function or lambda (SHAPE): nfcxx gives such code the line of the
#   first like it in the unit.
# - calls: the `calls=` records whose callee is its `_impl`, from callers other than its cfunc wrapper, plus its
#   entries through the wrapper. The VM calls the wrapper through a function pointer, which has no record, so an entry
#   is counted by the wrapper's own call to its argument helper or bc2cpp_cfunc_result (once per entry, also when
#   nfcxx inlined the `_impl` into the wrapper), or its call to the `_impl` if that is more. A call from compiled code
#   that nfcxx inlined has no record either: a method that ran with no count at all has calls "unknown" and is never
#   cold by --max-calls (only by --max-ir); the summary says how many.
# The counts of an object built without --profile-ir (mruby, libc) are not in the CG; that does not matter here, the
# candidates are all in the generated code.

require 'set'

max_calls = 0
max_ir = nil
why = nil
args = ARGV.dup
while (flag = args.first&.then { |a| a[/\A--(max-calls|max-ir|why)(?:=(.*))?\z/] && a })
  args.shift
  name, value = flag.delete_prefix('--').split('=', 2)
  value ||= args.shift
  case name
  when 'max-calls' then max_calls = Integer(value)
  when 'max-ir' then max_ir = Integer(value)
  else why = value
  end
end
out, cg_arg, *sources = args
abort 'usage: cold_list_from_ir.rb [--max-calls N] [--max-ir N] [--why KEY] OUT CG SOURCE...' if out.nil? || cg_arg.nil? || sources.empty?

module ColdListFromIr
  HEADER = %r{\A// (?:ENTRY_SPECIALIZED )?([^\s#]+#\S+) \(compiled from irep }
  # A function definition's first line: `[static ][[maybe_unused]] ... NAME(mrb_state* M...` ending with `{`.
  DEF = /\A(?:static |inline |\[\[maybe_unused\]\] |BC2CPP_SHARED_FN |__attribute__\(\([^)]*\)\) )*[\w:<>*&\s]+?\b([A-Za-z_][\w$]*)\(mrb_state\*[^;]*\{\s*\z/

  module_function

  # CodeGen#cpp_name: the C++ name of `owner`'s method `name`.
  def cpp_name(key)
    owner, name = key.split('#', 2)
    "#{owner}_#{name}".gsub(/[^a-zA-Z0-9_]/) { |c| ':.'.include?(c) ? '_' : format('$%02x', c.ord) }
  end

  # Lines that open or close a function or a lambda (`X_impl(...) {`, `int bc2cpp_ai = ...`, `[&]() ... {`, `};`):
  # nfcxx can give instructions of the same shape elsewhere such a line (a lambda's or a template's code takes the line
  # of the first like it), so in another function they do not say whose body runs.
  SHAPE = /\[&\]|\bbc2cpp_ai = |\A\s*\}[\s;)]*\z/

  # { path => { line => key } } and { function name => key } for the generated `files`; a SHAPE or DEF line maps to
  # [key] (the method's only in its own functions).
  def regions(files)
    lines_of = {}
    functions = {}
    files.each do |path|
      map = {}
      key = nil
      prefix = nil
      File.foreach(path).with_index(1) do |line, n|
        if (m = HEADER.match(line))
          key = m[1]
          prefix = cpp_name(key)
        elsif key && (d = DEF.match(line))
          name = d[1]
          if name.start_with?(prefix) || name.start_with?("bc2cpp_xrow_#{prefix}")
            functions[name] ||= key
          else
            key = nil
          end
        end
        map[n] = SHAPE.match?(line) || DEF.match?(line) ? [key] : key if key
      end
      lines_of[path] = map
    end
    [lines_of, functions]
  end

  # Every key a header of `files` names.
  def keys(files)
    files.flat_map { |path| File.foreach(path).filter_map { |l| HEADER.match(l)&.[](1) } }.uniq
  end

  # Reads callgrind's format as `--profile-ir` writes it (name compression, `positions: line`, one event Ir).
  # Yields [:cost, file, line, ir] for each self-cost line and [:call, callee, count] for each call record (the cost line
  # after a `calls=` line is the call's inclusive cost and is not self cost).
  def each_record(path)
    names = Hash.new { |h, k| h[k] = {} }
    resolve = lambda do |kind, text|
      m = /\A\((\d+)\)(?: (.*))?\z/.match(text.strip)
      return text.strip unless m

      m[2] ? names[kind][m[1]] = m[2] : names[kind].fetch(m[1])
    end
    file = nil
    fn_file = nil
    fn = nil
    first = false
    callee = nil
    in_call = false
    last_line = 0
    File.foreach(path) do |raw|
      line = raw.chomp
      case line
      when /\Afl=(.*)/ then fn_file = file = resolve.call(:fl, Regexp.last_match(1))
      when /\Af[ie]=(.*)/ then file = resolve.call(:fl, Regexp.last_match(1))
      when /\Afn=(.*)/
        fn = resolve.call(:fn, Regexp.last_match(1))
        file = fn_file
        first = true
      when /\Acf[il]=(.*)/ then resolve.call(:fl, Regexp.last_match(1))
      when /\Acob=(.*)/, /\Aob=(.*)/ then resolve.call(:ob, Regexp.last_match(1))
      when /\Acfn=(.*)/ then callee = resolve.call(:fn, Regexp.last_match(1))
      when /\Acalls=(\d+)/
        yield [:call, callee, Integer(Regexp.last_match(1)), nil, fn]
        in_call = true
      when /\A([+-]?\d+|\*)\s+(\d+)/
        pos = Regexp.last_match(1)
        cost = Integer(Regexp.last_match(2))
        last_line = case pos
                    when '*' then last_line
                    when /\A[+-]/ then last_line + Integer(pos)
                    else Integer(pos)
                    end
        if in_call
          in_call = false
        else
          yield [:cost, file, last_line, cost, fn, first]
          first = false
        end
      end
    end
  end

  # What a cfunc wrapper calls once per entry: its argument helper and the result wrapper.
  ENTRY_HELPERS = /\A(?:mrb_get_args|bc2cpp_args_\w+|bc2cpp_cfunc_result)\z/

  # [name, nested] for a function name as the CG prints it (demangled): `ns::X_impl(mrb_state*, ...)` is X_impl, and
  # nested when it is a lambda or local class inside X_impl (`X_impl(...)::{lambda()#1}::operator()() const`).
  def function_name(printed)
    s = printed.to_s.sub(/\.nfcxx_ir\z/, '')
    head, rest = s.split('(', 2)
    [head.to_s.split('::').last.to_s.strip, rest.to_s.include?(')::')]
  end

  # The source `cg_file` names: same basename, then the longest common path suffix.
  def match_source(cg_file, by_base)
    candidates = by_base[File.basename(cg_file.to_s)]
    return nil if candidates.nil? || candidates.empty?
    return candidates.first if candidates.size == 1

    parts = cg_file.split('/').reverse
    candidates.max_by { |c| c.split('/').reverse.zip(parts).take_while { |a, b| a == b }.size }
  end
end

files = sources.flat_map do |s|
  File.directory?(s) ? Dir[File.join(s, '**/*.{cpp,cxx,h}')].sort : [s]
end.map { |f| File.expand_path(f) }.uniq
keys = ColdListFromIr.keys(files)
abort "cold_list_from_ir: no `// Owner#name (compiled from irep` header in #{sources.join(' ')}" if keys.empty?
lines_of, functions = ColdListFromIr.regions(files)
by_base = files.group_by { |f| File.basename(f) }
impl_key = keys.to_h { |k| ["#{ColdListFromIr.cpp_name(k)}_impl", k] }
wrapper_key = keys.to_h { |k| [ColdListFromIr.cpp_name(k), k] }

ir = Hash.new(0)
calls = Hash.new(0)
from_wrapper = Hash.new(0)
entries = Hash.new { |h, k| h[k] = Hash.new(0) }
unmatched_ir = Hash.new(0)
source_of = {}
cgs = cg_arg.split(',')
cgs.each do |cg|
  ColdListFromIr.each_record(cg) do |kind, a, b, c, fn, first|
    if kind == :call
      name, nested = ColdListFromIr.function_name(a)
      caller, caller_nested = ColdListFromIr.function_name(fn)
      wrapper = !caller_nested && wrapper_key[caller]
      if wrapper && ColdListFromIr::ENTRY_HELPERS.match?(name)
        entries[wrapper][name] += b
      elsif (key = !nested && impl_key[name])
        wrapper == key ? from_wrapper[key] += b : calls[key] += b
      end
      next
    end
    # The line says whose body an instruction is (nfcxx inlines one method's `_impl` into another's), but not on a
    # function's first cost line: nfcxx gives a function's first instructions the line of the code before it. That
    # line, and a line in no method's region (a runtime helper inlined into the method), go to the method whose
    # function (its `_impl`, wrapper, a lambda in it) it is, if any. So does every line of a lambda that takes
    # parameters (`::{lambda(RArray*)#1}`, from a macro such as BC2CPP_OWNERS): nfcxx gives its code the line of the
    # first lambda like it in the unit, which can be in another method.
    owner = functions[ColdListFromIr.function_name(fn).first]
    src = source_of.fetch(a) { source_of[a] = ColdListFromIr.match_source(a, by_base) }
    unmatched_ir[a] += c if src.nil?
    key = src && !first && !fn.to_s.match?(/::\{lambda\([^)]/) ? lines_of[src][b] : nil
    key = key.first == owner ? owner : nil if key.is_a?(Array)
    key ||= owner
    ir[key] += c if key
    warn "why #{why}: #{fn} #{a}:#{b} #{c}#{first ? ' (first line)' : ''}" if why && key == why
  end
end
abort "cold_list_from_ir: #{cg_arg} counts no line of #{sources.join(' ')}; is it the profile of these sources?" if ir.empty?

# The VM enters a method through its cfunc wrapper by a function pointer (no record), but the wrapper's own call to
# its argument helper or bc2cpp_cfunc_result is recorded, once per entry, even when nfcxx inlined the `_impl` into it.
keys.each { |k| calls[k] += [from_wrapper[k], *entries[k].values].max }

warn "why #{why}: Ir #{ir[why]}, calls #{calls[why]} (#{from_wrapper[why]} from its wrapper, entries #{entries[why]})" if why

total_ir = ir.values.sum
ran = keys.select { |k| ir[k].positive? }
unknown = ran.select { |k| calls[k].zero? }
cold = keys.select do |k|
  ir[k].zero? || (calls[k].positive? && calls[k] <= max_calls) || (max_ir && ir[k] <= max_ir)
end.sort
puts "methods #{keys.size} (#{functions.size} functions) in #{files.size} sources; #{cgs.size} profile(s)"
puts "ran #{ran.size}; ran with no call record (inlined or called through a pointer only) #{unknown.size}"
puts "Ir on the methods' lines #{total_ir}; Ir in other sources of the profile #{unmatched_ir.values.sum}"
[0, 1, 10, 100, 1_000, 10_000, 100_000].each do |bound|
  puts format('  called <= %-7d %5d (no record counts as 0 only when the method never ran)', bound,
              keys.count { |k| ir[k].zero? || (calls[k].positive? && calls[k] <= bound) })
end
File.write(out, <<~HEAD + cold.join("\n") + "\n")
  # COLD_COMPACT (bc2cpp tools/bc2cpp/cold_compact.rb): compiled methods an nfcxx --profile-ir run never entered or
  # called at most #{max_calls} times#{max_ir ? " or that retired at most #{max_ir} instructions" : ''}.
  # Generated by scripts/bc2cpp/cold_list_from_ir.rb; a method not listed keeps the inline code.
HEAD
puts "cold #{cold.size} (never ran, or <= #{max_calls} calls#{max_ir ? ", or <= #{max_ir} Ir" : ''}) -> #{out}"
