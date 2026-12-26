#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/pathb-c-emit.rb gives registers that are never live at once one C variable, and mrbbc_user_yield's halved dispatch
# a table: a compiler that keeps every variable on the stack (tcc, gcc -O0) otherwise makes frames of megabytes. The IR here has a register
# that a loop reads again after its text's last read, and one that is read past a label: each keeps a variable of its own.
#
#   bundle exec ruby tests/bc2cpp/pathb_c_share.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'

ROOT = File.expand_path('../..', __dir__)
EMIT = File.join(ROOT, 'scripts/pathb-c-emit.rb')

def emit(functions)
  ir = '(ir-module "m" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))' \
       "\n(producer \"mruby-4.0\")\n(abi-type \"MV\" 8 8 (memory))\n#{functions}"
  Dir.mktmpdir('pathb-c-share') do |dir|
    File.write(File.join(dir, 'm.ir'), ir)
    out, err, st = Open3.capture3(RbConfig.ruby, EMIT, File.join(dir, 'm.ir'))
    raise "emit: #{err}" unless st.success?

    out
  end
end

# n turns: each adds the kept %1 (n + 7), reached again by the goto after its last read, and a chain of 40 short-lived values
chain = (0...40).map { |i| "      (let %#{100 + i} long (wadd long #{i.zero? ? '%3' : "%#{99 + i}"} (const long #{i})))\n" }.join
branch = (0...40).map { |i| "        (let %#{200 + i} long (wadd long #{i.zero? ? '%139' : "%#{199 + i}"} (const long 1)))\n" }.join
c = emit(<<~IR)
    (function "share_loop" (ret long) (params (param %0 "n" long))
      (let %1 long (wadd long %0 (const long 7)))
      (let %2 long (const long 0))
      (let %3 long (const long 0))
      (label "again")
      (let %4 long (wadd long %3 %1))
      (set %3 %4)
  #{chain}
      (let %5 bool (lt.s long %2 (const long 1)))
      (if %5 (then
  #{branch}
        (set %3 %239))
        (else (set %3 %139)))
      (let %6 long (wadd long %2 (const long 1)))
      (set %2 %6)
      (let %7 bool (lt.s long %2 %0))
      (if %7 (then (goto "again")))
      (return %3))
IR
body = c[/share_loop\(long p0\) \{.*?^\}/m] or raise "no function:\n#{c}"
variables = body.scan(/^  (?:long|_Bool) (\w+) = /).flatten
raise "#{variables.size} variables: #{variables}" unless variables.size.between?(5, 9)
raise "the loop's registers: #{variables}" unless %w[r1 r2 r3].all? { |r| variables.include?(r) }

want = lambda do |n|
  acc = 0
  i = 0
  loop do
    acc += n + 7 + (0...40).sum
    acc += 40 if i < 1
    i += 1
    break acc unless i < n
  end
end
Dir.mktmpdir('pathb-c-share') do |dir|
  file = File.join(dir, 'm.c')
  File.write(file, "#{c}\n#include <stdio.h>\nint main(void) { for (long n = 0; n < 6; n++) printf(\"%ld\\n\", share_loop(n)); return 0; }\n")
  %w[-O0 -O2].each do |level|
    exe = File.join(dir, 'm')
    _, err, st = Open3.capture3(ENV.fetch('CC', 'cc'), '-std=gnu99', level, '-DMRBBC_VALUE=8', "-I#{ROOT}/tests/mrbbc/runtime", '-ffunction-sections', '-Wl,--gc-sections', file, '-o', exe)
    raise "cc: #{err}\n#{c}" unless st.success?

    out, = Open3.capture2(exe)
    raise "#{level}: #{out}, want #{(0...6).map(&want)}" unless out.lines.map(&:to_i) == (0...6).map(&want)
  end
end

# blocks 0 to 3, tested in halves as mrbbc_lower writes them
one = ->(k) { "(let %#{20 + k} bool (eq long %4 (const long #{k})))\n(if %#{20 + k} (then (eval (call void &\"mrb_b#{k}\" %0 %2 %3 %5 %6 %7)) (return)))\n" }
blocks = (0...4).map do |k|
  "(function \"mrb_b#{k}\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\"))) (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"argc\" long) " \
    '(param %3 "frame" (ptr (struct "MV"))) (param %4 "home" (ptr (struct "MV"))) (param %5 "disp" (ptr (struct "MV")))) (return))'
end
c = emit(<<~IR)
  #{blocks.join("\n")}
  (function "mrbbc_user_yield" (ret void) (params (param %0 "ret" (ptr (struct "MV"))) (param %1 "blk" (ptr (const (struct "MV")))) (param %2 "argv" (ptr (struct "MV"))) (param %3 "argc" long))
    (let %4 long (call long &"mrbbc_blk_id" %1))
    (let %5 (ptr unsigned_char) (call (ptr unsigned_char) &"mrbbc_blk_frame" %1))
    (let %6 (ptr unsigned_char) (call (ptr unsigned_char) &"mrbbc_blk_home" %1))
    (let %7 (ptr unsigned_char) (call (ptr unsigned_char) &"mrbbc_blk_disp" %1))
    (let %8 bool (lt.s long %4 (const long 2)))
    (if %8 (then
    #{one.(0)}#{one.(1)}) (else
    #{one.(2)}#{one.(3)}))
    (return))
IR
raise "no table:\n#{c}" unless c.include?('tbl[4])') && c.include?('mrb_b0, mrb_b1, mrb_b2, mrb_b3,')
puts 'pathb-c-emit: shared variables and the halved block dispatch passed'
