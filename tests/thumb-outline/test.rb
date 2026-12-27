#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/thumb-outline.rb: what it moves out of line, and what it must leave. The text cases need no Arm tools
# (the sizes are taken as 2 bytes an instruction); with arm-none-eabi-gcc and qemu-arm the last case runs a program.

require_relative "../../scripts/thumb-outline"
require "tmpdir"

module ThumbOutline
  class << self
    alias real_sizes sizes
    def sizes(_lines, insns, _cc) = insns.each { |i| i.size = 2 }
  end
end

$failed = 0
def check(name, ok)
  return if ok

  warn "FAIL #{name}"
  $failed += 1
end

def func(name, body)
  "\t.type\t#{name}, %function\n#{name}:\n#{body}\t.size\t#{name}, .-#{name}\n"
end

def run(src) = ThumbOutline.outline(src.lines, cc: [])

# the body repeated by two functions, between a prologue that saves lr and a return
BODY = "\tmovs\tr1, #1\n\tadds\tr0, r0, r1\n\tmovs\tr2, #2\n\tadds\tr0, r0, r2\n\tmovs\tr3, #3\n\tadds\tr0, r0, r3\n"
def pushed(name, body) = func(name, "\tpush\t{r4, lr}\n#{body}\tmovs\tr4, ##{name[-1]}\n\tpop\t{r4, pc}\n")

out, stats = run(pushed("f1", BODY) + pushed("f2", BODY))
text = out.join
check("plain: moved", stats[:functions] == 1 && text.scan("bl\t__thumb_outlined_0").size == 2)
check("plain: returns", text.include?("__thumb_outlined_0:\n") && text.include?("\tbx\tlr\n"))

# a leaf function keeps its return address in lr
out, stats = run(func("f1", "#{BODY}\tmovs\tr4, #1\n\tbx\tlr\n") + func("f2", "#{BODY}\tmovs\tr4, #2\n\tbx\tlr\n"))
check("leaf: lr is live", stats[:functions].zero? && out.join !~ /\bbl\t/)

# shrink wrapping: the path before the push still has the return address in lr
wrapped = ->(n) { func("f#{n}", "#{BODY}\tcbz\tr0, .L#{n}\n\tpush\t{r4, lr}\n\tmovs\tr4, ##{n}\n\tpop\t{r4, pc}\n.L#{n}:\n\tbx\tlr\n") }
_, stats = run(wrapped.(1) + wrapped.(2))
check("before the push: lr is live", stats[:functions].zero?)

# lr written again before any read makes it dead even in a function that never pushes it
_, stats = run(%w[f1 f2].map { |n| func(n, "#{BODY}\tpop\t{r4, lr}\n\tmovs\tr4, ##{n[-1]}\n\tbx\tlr\n") }.join)
check("lr reloaded after: dead", stats[:functions] == 1)

# a return becomes a jump, which needs no lr
tail = "#{BODY}\tbx\tlr\n"
out, stats = run(func("f1", "\tnop\n#{tail}") + func("f2", "\tmovs\tr5, #5\n#{tail}"))
check("exit: b.w", stats[:functions] == 1 && out.join.scan("b.w\t__thumb_outlined_0").size == 2)

# a call ends a sequence and becomes the jump at its end
call = "#{BODY}\tbl\tg\n"
out, = run(pushed("f1", call) + pushed("f2", call))
check("call: tail jump", out.join.include?("\tb.w\tg\n\t.size\t__thumb_outlined_0"))

# an IT block, a literal load, a read of pc or lr and inline asm stay
["\tit\teq\n\tmoveq\tr0, #1\n", "\tldr\tr0, .L9\n", "\tmov\tr0, pc\n", "\tmov\tr0, lr\n",
 "@APP\n\tmovs\tr0, #9\n@NO_APP\n"].each do |x|
  body = (x + "\tmovs\tr0, #1\n") * 4
  out, = run(pushed("f1", body) + pushed("f2", body))
  outlined = out.drop_while { |l| !l.include?(".section") }.join
  check("left alone: #{x.strip.tr("\n\t", "  ")}", outlined !~ /moveq|\.L9|pc\n|lr\n\t(?!\.size)|#9/)
end

# moving sp keeps a sequence in place unless it leaves the function
spill = "\tsub\tsp, sp, #8\n#{BODY}\tadd\tsp, sp, #8\n"
out, = run(pushed("f1", spill) + pushed("f2", spill))
bodies = out.join.split(/^__thumb_outlined_\d+:\n/).drop(1)
check("sp: not moved by a called one", bodies.all? { |b| b !~ /\bsp\b/ || b =~ /pop\t\{r4, pc\}/ })

# the program, assembled and run
cc = "arm-none-eabi-gcc"
if system("command -v #{cc} > /dev/null") && system("command -v qemu-system-arm > /dev/null")
  warn "thumb-outline: running the program case"
  class << ThumbOutline
    alias sizes real_sizes
  end
  Dir.mktmpdir do |dir|
    c = "#{dir}/p.c"
    File.write(c, <<~SRC)
      #include <stdio.h>
      #define F(n) __attribute__((noinline)) int f##n(int a, int b) { int r = 0; \\
        for (int i = 0; i < a; i++) r += (i * b) ^ (i + 7); printf("%d %d %d\\n", r, a, b); return r * b + a; }
      F(1) F(2) F(3)
      __attribute__((noinline)) int leaf1(int a) { return ((a * 33) ^ (a >> 3)) + 1234567; }
      __attribute__((noinline)) int leaf2(int a) { return ((a * 33) ^ (a >> 3)) + 1234567; }
      int main(void) { int s = f1(10, 3) + f2(20, 5) + f3(30, 7) + leaf1(99) + leaf2(-5); printf("%d\\n", s); return 0; }
    SRC
    root = File.expand_path("../..", __dir__)
    m4 = "#{root}/tests/mrbbc/cortex-m4"
    flags = %w[-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -ffunction-sections]
    link = ["--specs=rdimon.specs", "-nostartfiles", "-Wl,--wrap=_sbrk", "-T", "#{m4}/cortex-m4.ld", "#{m4}/startup.c"]
    system(cc, *flags, "-S", "-o", "#{dir}/p.s", c, exception: true)
    lines, stats = ThumbOutline.outline(File.readlines("#{dir}/p.s"), cc: [cc, *flags])
    File.write("#{dir}/o.s", lines.join)
    check("program: something moved", stats[:functions].positive?)
    out = %w[p o].map do |n|
      system(cc, *flags, *link, "-o", "#{dir}/#{n}", "#{dir}/#{n}.s", exception: true)
      [IO.popen(["#{m4}/qemu.sh", "#{dir}/#{n}"], &:read), $?.exitstatus]
    end
    check("program: same output #{out.inspect}", out[0] == out[1] && out[0][1].zero?)
  end
else
  warn "thumb-outline: run case skipped (needs arm-none-eabi-gcc and qemu-system-arm)"
end

exit($failed.zero? ? 0 : 1)
