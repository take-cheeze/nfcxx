#!/usr/bin/env ruby
# frozen_string_literal: true
# The assembly cache's cut of tools/pathb-cg's output (PathbAsmCache, scripts/pathb-function-cache.rb), with what no Rust program here
# reaches: a jump table, a shared return, constants of three sizes in the one pool, a name with a `$`. A first module's functions are
# stored; a second, where the labels are numbered otherwise, restores them and must assemble, link and give the same results.
# ruby tests/mrustc/check-asm-cut.rb   (x86-64 Linux; QBE=PATH cuts that generator's output)
require "open3"
require "tmpdir"
Fail = Class.new(StandardError)
require_relative "../../scripts/pathb-cg"
require_relative "../../scripts/pathb-function-cache"
exit unless RUBY_PLATFORM.match?(/x86_64-linux/)

CG = ENV["QBE"] || PathbCg.path
# (%b.. in a callee-saved register across the calls: the returns pop, so pathb-cg has them once)
PICK = <<~IL
  export function d $pick$h1(w %n, d %x) {
  @start
  	%a =d mul %x, d_1.5
  	%k =l extsw %n
  	%c =w cultw %n, 5
  	jnz %c, @sw, @other
  @sw
  	jtab %n, @other, @c0, @c1, @c2, @c3, @c4
  @c0
  	ret %a
  @c1
  	%r1 =d call $twice(d %x)
  	%s1 =d swtof %n
  	%t1 =d add %r1, %s1
  	ret %t1
  @c2
  	%f =s truncd %x
  	%g =s mul %f, s_0.25
  	%r2 =d exts %g
  	ret %r2
  @c3
  	%r3 =d neg %x
  	ret %r3
  @c4
  	%r4 =d call $twice(d d_7.25)
  	%s4 =d sltof %k
  	%t4 =d add %r4, %s4
  	ret %t4
  @other
  	ret d_100.125
  }
IL
TWICE = "export function d $twice(d %x) {\n@start\n\t%r =d add %x, %x\n\tret %r\n}\n"
FIRST = "export function d $first(w %n, d %x) {\n@start\n\tjnz %n, @a, @b\n@a\n\t%r =d mul %x, d_3.5\n\tret %r\n@b\n\tret d_9.75\n}\n"
MAIN_C = <<~C
  #include <stdio.h>
  double pick(int, double) __asm__("pick$h1"), first(int, double);
  int main(void) { for (int i = 0; i < 6; i++) printf("%g ", pick(i, 3)); printf("%g %g\\n", first(0, 2), first(1, 2)); }
C
WANT = "4.5 7 0.75 -3 18.5 100.125 9.75 7\n"

def compile(il)
  asm, err, status = Open3.capture3(CG, "-", stdin_data: il)
  abort "FAIL #{CG}: #{err}" unless status.success?
  asm
end

def cache(tmp, keys)
  File.write(File.join(tmp, "asm-keys"), "#{File.join(tmp, 'asm')}\n#{keys}")
  ENV["NFCXX_ASM_CACHE"] = tmp
  PathbAsmCache.open
end

Dir.mktmpdir do |tmp|
  File.write("#{tmp}/main.c", MAIN_C)
  run = lambda do |asm|
    File.write("#{tmp}/m.s", asm)
    out, status = Open3.capture2e("cc", "-o", "#{tmp}/m", "#{tmp}/main.c", "#{tmp}/m.s")
    abort "FAIL link: #{out}" unless status.success?
    Open3.capture2("#{tmp}/m").first
  end
  key = { "pick$h1" => "1" * 64, "twice" => "2" * 64, "first" => "3" * 64 }
  whole = compile(PICK + TWICE + FIRST)
  abort "FAIL the program has no jump table" unless ENV["QBE"] || whole.include?(".Lxjt")
  abort "FAIL the whole module" unless run.call(whole) == WANT
  stored = cache(tmp, key.map { |name, k| "L #{k} #{name}\n" }.join)
  abort "FAIL store_file" unless stored.store_file(whole)
  abort "FAIL stored #{stored.stored_names}" unless stored.stored_names.sort == key.keys.sort
  # a module that has only `first`: its labels and constants start at 0, as pick's did
  rest = compile(FIRST)
  restored = cache(tmp, key.map { |name, k| "#{name == 'first' ? 'L' : 'R'} #{k} #{name}\n" }.join)
  text = rest + restored.finish(rest, "", -> { "" })
  abort "FAIL the restored module" unless run.call(text) == WANT
  labels = text.scan(/^(\.L\S+):/).flatten
  abort "FAIL a label twice" unless labels.uniq == labels
end
puts "asm cut checks passed"
