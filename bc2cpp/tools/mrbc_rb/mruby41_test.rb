# frozen_string_literal: true

# mruby 4.1's codegen fixes, opt in (MrbcRb.options[:mruby41]: with_options(mruby41: true), `mrbc_rb --mruby41`, run_mrbc's
# mruby41). Off, the emitter keeps the fork's codegen byte for byte (golden_test.rb); on:
#   an endless def without parentheses whose body reads its block late, or has local variables, is laid out as `def f()`'s
#   #6874  a bare `nil?` as an if/unless condition tests self (LOADSELF; the fork loads nil, so it is always true)
#   #6854  an array literal with a splat has no static length when a pattern matches it (the fork counts `*a` as one element)
#   #6830  string literal patterns, double-quoted and interpolated (the fork's grammar reads only '...' and %q there)
#   and a fix of the fork's and 4.1.0's own: a case/in whose subject is a variable keeps it in the subject register, which
#   the clauses after the first read (the peephole folded that write into the first clause's copy)
#   and another of both: an assignment to a variable outside the block, whose value is used, leaves the value in its
#   register (gen_setupvar dropped the MOVE, so `f(out, last = v)` passed what the register held before)
#   bundle exec ruby bc2cpp/tools/mrbc_rb/mruby41_test.rb      (no oracle needed)
#   MRUBY41=<mruby 4.1 bin dir> ...   also runs each program's .mrb on that mruby and compares with it running the source

require 'stringio'
require 'tmpdir'
require_relative 'cli'
require_relative 'codedump'

failures = 0
checks = 0
check = lambda do |ok, what|
  checks += 1
  next if ok

  failures += 1
  puts "FAIL #{what}"
end

on = ->(src) { MrbcRb.with_options(mruby41: true) { MrbcRb.compile(src, 't.rb') } }
off = ->(src) { MrbcRb.compile(src, 't.rb') }
listing = ->(image) { MrbcRb::Codedump.listing(MrbcRb::RiteDump.parse(image)) }
refused = lambda do |src|
  off.call(src)
  false
rescue MrbcRb::Unsupported
  true
end

# #6874: the receiver of a bare nil? is self. Each program's last value is what MRUBY41 compares.
NIL_P = {
  'if' => "class K\n  def f\n    if nil?\n      :yes\n    else\n      :no\n    end\n  end\nend\nK.new.f\n",
  'unless' => "class K\n  def f\n    r = false\n    unless nil?\n      r = true\n    end\n    r\n  end\nend\nK.new.f\n",
  'ternary' => "def f = (nil? ? 1 : 2)\nf\n",
  'modifier' => "def f = (:set unless nil?)\nf\n",
  'statement' => "def f\n  x = 0\n  x = 1 if nil?\n  x\nend\nf\n",
  'nil receiver' => "class NilClass\n  def g = (nil? ? :nil : :obj)\nend\nnil.g\n"
}.freeze
NIL_P.each do |name, src|
  a = listing.call(on.call(src))
  b = listing.call(off.call(src))
  check.call(a.match?(/LOADSELF\s+R\d+\s+\(R0\)\n\s*\d+\s+\d+\s+JMPNIL/) && !a.match?(/LOADNIL\s+R\d+\s+\(nil\)\n\s*\d+\s+\d+\s+JMPNIL/),
             "nil? #{name}: on does not test self:\n#{a}")
  check.call(!b.include?('LOADSELF'), "nil? #{name}: off tests self (the fork tests nil)")
end
# An explicit receiver is unchanged.
["x = nil\nx.nil? ? 1 : 2\n", "nil.nil? ? 1 : 2\n", "def f(a) = (a.nil? ? 1 : 2)\nf(1)\n"].each do |src|
  check.call(on.call(src) == off.call(src), "nil? with a receiver changed: #{src.inspect}")
end

# #6854: a literal with a splat is matched at run time (deconstruct and size); without a splat the static length stays.
SPLAT = {
  'case' => "a = [1, 2]\ncase [*a]\nin [1, 2] then :match\nelse :nomatch\nend\n",
  'in' => "a = [1, 2]\n[*a] in [1, 2]\n",
  'in short' => "a = [1, 2]\n[*a] in [1, 2, 3]\n",
  'middle' => "a = [1, 2]\n[1, *a, 4] in [1, 1, 2, 4]\n",
  'empty splat' => "a = []\n[*a] in []\n"
}.freeze
SPLAT.each do |name, src|
  a = listing.call(on.call(src))
  b = listing.call(off.call(src))
  check.call(a.include?(':deconstruct') && a.include?(':size'), "splat #{name}: on has no run-time match:\n#{a}")
  check.call(!b.include?(':deconstruct'), "splat #{name}: off is not the fork's static match")
end
["case [1, 2]\nin [1, 2] then :m\nend\n", "[1, 2] in [1, 2]\n", "a = 1\n[a, 2] in [1, 2]\n"].each do |src|
  check.call(on.call(src) == off.call(src), "no splat changed: #{src.inspect}")
end

# #6830: string literal patterns. Off, a double-quoted or interpolated one is the fork's syntax error (Unsupported here).
STRINGS = {
  'double' => "case \"hello\"\nin \"hello\" then :match\nend\n",
  'single subject' => "case 'world'\nin \"world\" then :double\nend\n",
  'alternation' => "case \"ab\"\nin \"ab\" | \"cd\" then :alt\nend\n",
  'interpolated' => "e = \"lo\"\ncase \"hello\"\nin \"hel\#{e}\" then :interp\nend\n",
  'in array' => "case [\"x\", 1]\nin [\"x\", n] then n\nend\n",
  'else' => "case \"zz\"\nin \"ab\" then 1\nelse :none\nend\n",
  'predicate' => "\"ab\" in \"ab\"\n",
  'mismatch' => "\"ab\" in \"cd\"\n"
}.freeze
STRINGS.each do |name, src|
  check.call(refused.call(src), "string pattern #{name}: off is not refused")
  image = begin
    on.call(src)
  rescue MrbcRb::Error => e
    check.call(false, "string pattern #{name}: on refused (#{e.message})")
    next
  end
  check.call(listing.call(image).include?(':==='), "string pattern #{name}: on does not test with ===")
end
# A single-quoted pattern is the fork's own: the same bytes either way.
src = "case 'a'\nin 'a' then 1\nend\n"
check.call(on.call(src) == off.call(src), 'single-quoted string pattern changed')

# The case/in subject register: written once (`MOVE Rh Rlocal`), read by each array or hash clause (`MOVE Rh+1 Rh`). Off,
# the fork's peephole folds the write into the first clause's read, so the second clause reads a register nothing wrote.
# The value each program prints with MRUBY41 (mruby 4.1 running the source has the fork's bug, so it is not the oracle).
SUBJECT = {
  'array' => ["def f(x)\n  case x\n  in [1, *r] then r\n  in [] then :empty\n  end\nend\n[f([1, 2]), f([])]\n", "[[2], :empty]\n"],
  'hash' => ["def f(x)\n  case x\n  in {a: Integer => v} then v\n  in {b: v} then [:b, v]\n  end\nend\n[f({a: 1}), f({b: 2})]\n",
             "[1, [:b, 2]]\n"],
  'three' => ["def f(x)\n  case x\n  in [] then 0\n  in [_] then 1\n  in [_, _] then 2\n  end\nend\n[f([]), f([5]), f([5, 6])]\n",
              "[0, 1, 2]\n"]
}.freeze
SUBJECT.each do |name, (src, _)|
  a = listing.call(on.call(src))
  b = listing.call(off.call(src))
  head = a[/MOVE\s+R(\d+)\s+R1\b/, 1]
  reads = head ? a.scan(/MOVE\s+R#{head.to_i + 1}\s+R#{head}\b/).size : 0
  check.call(head && reads >= 2, "subject #{name}: on does not keep the subject register:\n#{a}")
  check.call(!b.match?(/MOVE\s+R#{head}\s+R1\b/), "subject #{name}: off is not the fork's folded copy")
end
# A subject that is not a variable is unchanged (its value is computed into the register, no copy to fold).
src = "def f = [1]\ncase f\nin [1] then 1\nin [] then 0\nend\n"
check.call(on.call(src) == off.call(src), 'computed case/in subject changed')

# The value of an assignment to an outer variable: [program, the value it prints with MRUBY41].
UPVAR = {
  'argument' => ["def f(a, b) = [a, b]\no = nil\nl = nil\n[1].each { |v| o = f(o, l = v) }\n[o, l]\n", "[[nil, 1], 1]\n"],
  'block value' => ["l = nil\n[7, 8].map { |v| l = v }\n", "[7, 8]\n"],
  'chain' => ["a = b = nil\n[3].each { |v| a = b = v }\n[a, b]\n", "[3, 3]\n"],
  'or' => ["a = nil\n[3].map { |v| a ||= v }\n", "[3]\n"],
  'and' => ["a = 1\n[3].map { |v| a &&= v }\n", "[3]\n"],
  'array element' => ["a = nil\n[3].map { |v| [0, a = v] }\n", "[[0, 3]]\n"],
  'two levels' => ["a = nil\n[3].map { |v| [4].map { |w| a = w } }\n", "[[4]]\n"]
}.freeze
moves = ->(image) { listing.call(image).scan(/\bMOVE\s+R\d+/).size }
UPVAR.each do |name, (src, _)|
  check.call(moves.call(on.call(src)) > moves.call(off.call(src)), "assignment to an outer variable, #{name}: on keeps no MOVE")
end
# An unused value is stored straight from its register either way.
["a = nil\n[3].each { |v| a = v; 1 }\n", "a = nil\n[3].each { |v| a ||= v; 1 }\n"].each do |src|
  check.call(on.call(src) == off.call(src), "unused assignment to an outer variable changed: #{src.inspect}")
end

# The command line: --mruby41 includes the codegen fixes.
Dir.mktmpdir('mrbc_rb_mruby41') do |dir|
  path = File.join(dir, 's.rb')
  File.write(path, STRINGS['double'])
  out = StringIO.new
  status = MrbcRb::Cli.run(['--mruby41', '-g', '-o', '-', path], stdin: StringIO.new, stdout: out, stderr: StringIO.new, env: {}, prog: 'mrbc_rb')
  check.call(status.zero? && out.string.b == MrbcRb.with_options(mruby41: true, it_param: true, embedded_vars: true) { MrbcRb.compile(File.read(path), path) },
             'cli --mruby41 compiles a string pattern')
end

# MRUBY41: the .mrb of each program, its last value printed with p, prints what mruby 4.1 prints running the source.
if (bin = ENV.fetch('MRUBY41', '')) != ''
  mruby = File.join(bin, 'mruby')
  Dir.mktmpdir('mrbc_rb_mruby41_run') do |dir|
    NIL_P.merge(SPLAT).merge(STRINGS).each_with_index do |(name, body), i|
      prog = "v = begin\n#{body}end\np v\n"
      rb = File.join(dir, "p#{i}.rb")
      mrb = File.join(dir, "p#{i}.mrb")
      File.write(rb, prog)
      File.binwrite(mrb, MrbcRb.with_options(mruby41: true) { MrbcRb.compile(prog, rb) })
      want = IO.popen([mruby, rb], err: %i[child out], &:read)
      got = IO.popen([mruby, '-b', mrb], err: %i[child out], &:read)
      check.call(want == got && !want.include?('Error'), "MRUBY41 #{name}: source #{want.inspect}, .mrb #{got.inspect}")
    end
    SUBJECT.merge(UPVAR).each_with_index do |(name, (body, want)), i|
      prog = "v = begin\n#{body}end\np v\n"
      mrb = File.join(dir, "s#{i}.mrb")
      File.binwrite(mrb, MrbcRb.with_options(mruby41: true) { MrbcRb.compile(prog, 's.rb') })
      got = IO.popen([mruby, '-b', mrb], err: %i[child out], &:read)
      check.call(got == want, "MRUBY41 #{name}: .mrb #{got.inspect} (want #{want.inspect})")
    end
  end
end

# `alias $new $old` is mrbc_rb's extension only as a file's own statement: mrbc_lower renames the whole program
alias_ok = lambda do |src|
  on.call(src)
  true
rescue MrbcRb::Unsupported
  false
end
check.call(alias_ok.call("alias $a $b\n"), 'top-level global alias')
["def f\n  alias $a $b\nend\n", "alias $a $b if true\n", "[1].each { alias $a $b }\n"].each do |src|
  check.call(!alias_ok.call(src), "global alias not at the top: #{src.inspect}")
end

# `def f = xs.each { |x| yield x }` gets the block slot of `def f()` (the fork writes over the block); so does one that yields first
["def f = [1].each { |x| yield x }", "def f = [yield(1), yield(2)]", "def f = 1 + super", "def f = g && block_given?", "def f = yield 1"].each do |src|
  check.call(on.call("#{src}\n") == on.call("#{src.sub(' =', '() =')}\n"), "endless def layout: #{src}")
  check.call(off.call("#{src}\n") != off.call("#{src.sub(' =', '() =')}\n"), "endless def layout without mruby41: #{src}")
end
check.call(on.call("def f = (a = 4; a)\n") == on.call("def f() = (a = 4; a)\n"), 'endless def with a local')

# (English.rb ends in an alias: a file that is not the last of several)
two = [["alias $a $b\n", 'a.rb'], ["p 1\n", 'b.rb']]
check.call(MrbcRb.with_options(mruby41: true) { MrbcRb.compile_files(two) }.bytesize > 0, 'a file that ends in a global alias')

# (each file of several has its own frozen_string_literal comment, as in CRuby; mrbc's first one is every file's)
three = [["# frozen_string_literal: true\np 'a'\n", 'a.rb'], ["p 'b'\ndef m = 'c'\n", 'b.rb'], ["# frozen_string_literal: true\np 'd'\n", 'c.rb']]
literals = ->(image) { listing.call(image).scan(/\b(F?STRING)\s+R\d+.*?;?\s*([abcd])\b/).to_h(&:reverse) }
own = literals.call(MrbcRb.with_options(mruby41: true) { MrbcRb.compile_files(three) })
check.call(own == { 'a' => 'FSTRING', 'b' => 'STRING', 'c' => 'STRING', 'd' => 'FSTRING' }, "frozen_string_literal of each file: #{own}")
check.call(literals.call(MrbcRb.compile_files(three)).values.uniq == ['FSTRING'], "mrbc's frozen_string_literal of several files")

# `def f = expr` keeps the register of its block, which a super or a yield reads (mrbc's gives it to the first temporary)
src = "class B < A\n  def t = 'Row' + super\nend\n"
check.call(listing.call(on.call(src)).match?(/STRING\s+R2\b.*\n.*MOVE\s+R4\s+R1\b.*\n.*SUPER\s+R3/), 'super after a String in an endless def')
check.call(listing.call(on.call("def y = 'a' + yield\n")).match?(/STRING\s+R2\b.*\n.*BLKPUSH\s+R3/), 'yield after a String in an endless def')

# /(?<x>..)/ =~ s sets the local x with --mruby41, and is a plain match without it (mrbc's bytes)
src = "def f(s)\n  /(?<x>.)/ =~ s\n  x\nend\n"
check.call(listing.call(on.call(src)).include?('$~'), 'named captures set the locals')
check.call(!listing.call(MrbcRb.compile_files([["def f(s)\n  /(?<x>.)/ =~ s\nend\n", 'a.rb']])).include?('$~'), 'named captures without mruby41')

puts "mrbc_rb mruby41: #{checks} checks, #{failures} failures"
exit(failures.zero? ? 0 : 1)
