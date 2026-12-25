#!/usr/bin/env ruby
# frozen_string_literal: true

# A runtime trimmed to one program (the Wio Terminal's build, rpg-maker-clone's scripts/wio/mrbbc_mruby.bash): mrbrt.c
# compiled with -DMRBBC_NO_REGEXP=1 (no Onigmo) and the header scripts/mrbbc-used-builtins.rb writes from the program's IR
# (its builtin codes only). Each tests/mrbbc/trimmed program is lowered, emitted as C and linked with the whole runtime and
# with its trimmed one. patterns.rb (String patterns, which the trimmed runtime matches as literals, and Symbol blocks)
# prints the same with both; plain.rb, lists.rb and instance_names.rb too, built as the Wio's (sections the linker collects): only the last two, which
# ask the core classes' method lists by name, link the whole mrbbc_core_methods. responds.rb (--literal-respond-to) prints
# the same too, with the cut lists; responds_made.rb, whose respond_to? name is made at run time, is refused, and responds_def.rb
# is the lowerer's flag of that name. regexp.rb,
# uri.rb and dropped.rb (a computed Symbol block of a builtin the program passes nowhere else) run with the whole runtime, and with the trimmed one raise NotImplementedError naming what it left out.
# Also: the header keeps a code the runtime passes itself, and the script refuses a runtime call whose code it cannot
# account for.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
rt = File.join(root, 'tests/mrbbc/runtime')
dir = File.join(root, 'tests/mrbbc/trimmed')
mrbc = ENV.fetch('MRBC', File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'))
cc = ENV.fetch('CC', 'cc')
used_builtins = File.join(root, 'scripts/mrbbc-used-builtins.rb')
checks = 0
run = lambda do |*args|
  out, err, status = Open3.capture3(*args)
  abort "#{args.first(4).join(' ')}:\n#{out}#{err}" unless status.success?
  checks += 1
  out
end
check = lambda do |ok, what|
  abort "mrbbc trimmed runtime: #{what}" unless ok
  checks += 1
end

onig, onig_status = Open3.capture2(File.join(rt, 'naraku.sh'))
abort 'naraku.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")

Dir.mktmpdir('mrbbc-trimmed') do |work|
  lower = File.join(work, 'lower')
  src = File.join(root, 'tools/mrbbc')
  run.call('c++', '-std=c++17', '-O1', "-I#{src}", '-o', lower,
           *%w[mrb_rite.cpp mrb_lower.cpp mrbbc_lower_main.cpp].map { |f| File.join(src, f) })
  cflags = %W[-std=c99 -O1 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -I#{rt}]
  run.call(cc, *cflags, '-c', '-o', File.join(work, 'driver.o'), File.join(rt, 'driver.c'))
  full_rt = File.join(work, 'mrbrt_full.o')
  run.call(cc, *cflags, "-I#{onig_inc}", '-c', '-o', full_rt, File.join(rt, 'mrbrt.c'))

  # name.rb -> [the binary with the whole runtime, the binary with its trimmed runtime]; sections: the trimmed one is
  # compiled into a section for each function and object, and the linker drops the unreferenced ones
  build = lambda do |name, sections = false, literal = false|
    base = File.join(work, name)
    run.call(mrbc, '-o', "#{base}.rite", File.join(dir, "#{name}.rb"))
    File.write("#{base}.ir", run.call(lower, '--value=8', '--pointer=8', *(literal ? %w[--sym-ids] : []), "#{base}.rite"))
    File.write("#{base}.c", run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-c-emit.rb'), "#{base}.ir"))
    run.call(cc, '-std=c99', '-O1', '-w', '-DMRBBC_VALUE=8', "-I#{rt}", '-c', '-o', "#{base}.o", "#{base}.c")
    File.write("#{base}_used.h", run.call(RbConfig.ruby, used_builtins, *(literal ? %w[--literal-respond-to] : []), "#{base}.ir", rt))
    trimmed_rt = "#{base}_mrbrt.o"
    run.call(cc, *cflags, *(sections ? %w[-ffunction-sections -fdata-sections] : []), '-DMRBBC_NO_REGEXP=1', '-include',
             "#{base}_used.h", '-c', '-o', trimmed_rt, File.join(rt, 'mrbrt.c'))
    run.call(cc, '-o', "#{base}_full", "#{base}.o", full_rt, File.join(work, 'driver.o'), onig_lib, '-lm')
    run.call(cc, *(sections ? %w[-Wl,--gc-sections] : []), '-o', "#{base}_trimmed", "#{base}.o", trimmed_rt,
             File.join(work, 'driver.o'), '-lm')
    ["#{base}_full", "#{base}_trimmed"]
  end

  full, trimmed = build.call('patterns')
  want = run.call(full)
  got = run.call(trimmed)
  check.call(got == want, "patterns.rb prints\n#{got}with its trimmed runtime, and\n#{want}with the whole one")
  check.call(File.read(File.join(work, 'patterns_used.h')) =~ /MRBBC_USED_SEND0\(c\) \(.*MRBBC_M_TO_A/,
             'the header of patterns.rb leaves out MRBBC_M_TO_A, which mrbrt.c passes mrbbc_send0 itself')
  check.call(Open3.capture2e('nm', trimmed)[0] !~ /\bonig_/, 'the trimmed patterns binary links Onigmo')

  { 'plain' => false, 'lists' => true, 'instance_names' => true }.each do |name, whole|
    full, trimmed = build.call(name, true)
    want = run.call(full)
    got = run.call(trimmed)
    check.call(got == want, "#{name}.rb prints\n#{got}with its trimmed runtime, and\n#{want}with the whole one")
    syms = Open3.capture2e('nm', trimmed)[0]
    check.call((syms =~ /\bmrbbc_core_methods_cut$/ ? true : false) != whole,
               "the trimmed #{name} binary #{whole ? 'links' : 'lacks'} the cut method lists")
    check.call((syms =~ /\bmrbbc_core_methods$/ ? true : false) == whole,
               "the trimmed #{name} binary #{whole ? 'lacks' : 'links'} the whole method lists")
  end

  full, trimmed = build.call('responds', true, true)
  want = run.call(full)
  got = run.call(trimmed)
  check.call(got == want && want.start_with?('[true, false, true, false, true, false, true, false, "oops 1"]'),
             "responds.rb prints\n#{got}with its trimmed runtime, and\n#{want}with the whole one")
  syms = Open3.capture2e('nm', trimmed)[0]
  check.call(syms =~ /\bmrbbc_core_methods_cut$/ && syms !~ /\bmrbbc_core_(?:methods|extra)$/,
             'the trimmed responds binary links the whole method lists or mrbbc_core_extra')

  full, trimmed = build.call('responds_made', true, true)
  check.call(run.call(full) == "true\ntrue\ntrue\n", 'responds_made.rb with the whole runtime')
  _, err, status = Open3.capture3(trimmed)
  check.call(status.exitstatus == 1 && err =~ /the builtin 'downcase' by its name is not in this build .*\(NotImplementedError\)/,
             "responds_made.rb with its trimmed runtime: exit #{status.exitstatus}, stderr #{err}")

  # the lowerer's --literal-respond-to: the table has no string for a method the program only defs, and a made name is refused
  src_rb = File.join(dir, 'responds_def.rb')
  run.call(mrbc, '-o', "#{work}/def.rite", src_rb)
  [[], ['--literal-respond-to', '--no-private-names']].each do |flags|
    ir = run.call(lower, '--value=8', '--pointer=8', '--no-sym-names', *flags, "#{work}/def.rite")
    check.call(ir.include?('"never_asked\\000"') == flags.empty?, "responds_def.rb #{flags}: the string of never_asked")
    File.write("#{work}/def.ir", ir)
    File.write("#{work}/def.c", run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-c-emit.rb'), "#{work}/def.ir"))
    run.call(cc, '-std=c99', '-O1', '-w', '-DMRBBC_VALUE=8', "-I#{rt}", '-o', "#{work}/def", "#{work}/def.c", full_rt,
             File.join(work, 'driver.o'), onig_lib, '-lm')
    out, err, status = Open3.capture3("#{work}/def")
    want = "[true, false, false, false, true, true, 1]\n"
    if flags.empty?
      check.call(out.start_with?("#{want}true\n") && status.success?, "responds_def.rb: #{out}#{err}")
    else
      check.call(out == want && status.exitstatus == 1 && err =~ /respond_to\? of 'never_asked', a name made at run time, .*\(NotImplementedError\)/,
                 "responds_def.rb #{flags}: exit #{status.exitstatus}, #{out}#{err}")
    end
  end

  {
    'regexp' => 'Regexp is not in this build of the runtime (MRBBC_NO_REGEXP) (NotImplementedError)',
    'uri' => 'URI is not in this build of the runtime (MRBBC_NO_URI) (NotImplementedError)',
    'dropped' => /the builtin \d+ of mrbbc_send0 is not in this build of the runtime .*\(NotImplementedError\)/
  }.each do |name, error|
    full, trimmed = build.call(name)
    run.call(full)
    out, err, status = Open3.capture3(trimmed)
    last = err.lines.last.to_s.chomp
    check.call(status.exitstatus == 1 && out.empty? && (error.is_a?(Regexp) ? last =~ error : last.end_with?(error)),
               "#{name}.rb with its trimmed runtime: exit #{status.exitstatus}, stdout #{out.inspect}, stderr #{err}")
  end

  # a runtime call whose code is neither a constant nor a known forward
  fake = File.join(work, 'fake_rt')
  FileUtils.mkdir_p(fake)
  File.write(File.join(fake, 'mrbrt.c'), "static void f(int k) {\n  mrbbc_send0(&a, &b, k);\n}\n")
  _, err, status = Open3.capture3(RbConfig.ruby, used_builtins, File.join(work, 'patterns.ir'), fake)
  check.call(!status.success? && err.include?('mrbbc_send0 is passed the code k in f'),
             "an unaccounted runtime code: #{status.inspect} #{err}")
end
puts "mrbbc trimmed runtime: #{checks} checks passed"
