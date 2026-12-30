#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/pathb-qbe-split.rb (the IL in many files, each compiled by tools/pathb-cg and assembled on its own, for an IR too
# large for one run of the code generator) builds a program that prints what the whole-module IL does, from the default
# lowering and from --compact's, with the dispatchers as tables and as compare chains; a function more leaves the other files
# as they were; what needs the driver's work on the assembly is refused.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_qbe_split.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

B = ScriptWorldMrbbcBuild
emit = File.join(B::ROOT, 'scripts/pathb-qbe-emit.rb')
split = File.join(B::ROOT, 'scripts/pathb-qbe-split.rb')
runtime = File.join(B::ROOT, 'tests/mrbbc/runtime')
sources = [File.join(runtime, 'closed_world_prelude.rb'), File.join(B::ROOT, 'tests/mrbbc/stringio/program.rb')]
uv = MrbbcRuntimeCache.host_libraries(B.method(:capture))
onig_inc, onig_lib = B.capture(File.join(runtime, 'naraku.sh')).lines.map(&:chomp)
cflags = ['-std=c99', '-O0', '-DMRBBC_VALUE=8', '-DMRBBC_LIBUV=1', "-I#{runtime}", "-I#{onig_inc}", *uv.grep(/\A-I/)]
cc = ENV.fetch('CC', 'cc')
codegen = B.ensure_codegen

Dir.mktmpdir('mrbbc-qbe-split') do |dir|
  ir = File.join(dir, 'program.ir')
  File.binwrite(ir, B.lower_ir(sources: sources, dir: dir, value: '8'))
  objects = [*MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: []), *MrbbcRuntimeCache.host_objects(cc, cflags)]
  link = lambda do |program, exe|
    B.capture(cc, *cflags, *program, *objects, File.join(runtime, 'uv_driver.c'), onig_lib, *uv, '-lm', '-o', exe)
    Open3.capture3(exe).then { |o, e, s| [o, e, s.exitstatus] }
  end
  ssa = File.join(dir, 'program.ssa')
  out, err, st = Open3.capture3(RbConfig.ruby, emit, ir, binmode: true)
  raise "pathb-qbe-emit: #{err}" unless st.success?

  File.binwrite(ssa, out)
  File.binwrite(asm = File.join(dir, 'program.s'), B.capture(codegen, ssa))
  whole = link.call([asm], File.join(dir, 'program'))
  raise "the program did not run: #{whole.inspect}" unless whole[2] == 0 && !whole[0].empty?

  compact = File.join(dir, 'compact.ir')
  File.binwrite(compact, B.lower_ir(sources: sources, dir: dir, value: '8', flags: ['--mrbbc-compact']))
  raise '--compact lowers no send as one call' unless File.binread(compact).include?('mrbbc_send_ic')

  # (small files, and the largest functions in files of their own; the smaller ones have the data in several files too)
  { 'default' => [ir, 200_000, false, []], 'compact' => [compact, 20_000, true, ['--byte-strings']] }.each do |name, (file, bytes, many_data, flags)|
    out_dir = File.join(dir, "split-#{name}")
    B.capture(RbConfig.ruby, split, "--chunk-bytes=#{bytes}", '--big-bytes=40000', "--cg=#{codegen}", "--as=#{cc}", '--keep', *flags,
              file, out_dir)
    files = Dir.children(out_dir).grep(/\.ssa\z/)
    data = many_data ? files.grep(/\Adata_/).length > 1 : files.include?('data.ssa')
    raise "one file only: #{files}" unless files.grep(/\Ac_/).length > 1 && files.grep(/\Abig_/).any? && data

    strings = files.any? { |f| File.binread(File.join(out_dir, f)).match?(/ = \{ b "/) }
    raise "#{name}: the strings are #{strings ? 'string items' : 'bytes'}" unless strings == flags.empty?

    # The two dispatchers are tables of the functions.
    tables = files.map { |f| File.binread(File.join(out_dir, f)) }.join.scan(/^data \$(mrbbc_user_\w+)__tbl = /).flatten.sort
    raise "#{name}: the dispatchers' tables: #{tables}" unless tables == %w[mrbbc_user_call_kw mrbbc_user_yield]

    got = link.call(["@#{File.join(out_dir, 'objects.txt')}"], File.join(dir, "split-#{name}.exe"))
    raise "the split IL (#{name}) prints otherwise: #{got.inspect} and #{whole.inspect}" unless got == whole
  end

  # --no-dispatch-tables keeps the dispatchers' compare chains, which print the same.
  chains = File.join(dir, 'chains')
  B.capture(RbConfig.ruby, split, "--cg=#{codegen}", '--keep', '--no-dispatch-tables', ir, chains)
  raise 'a table with --no-dispatch-tables' if Dir[File.join(chains, '*.ssa')].any? { |f| File.binread(f).include?('__tbl = ') }

  got = link.call(["@#{File.join(chains, 'objects.txt')}"], File.join(dir, 'chains.exe'))
  raise "the compare chains print otherwise: #{got.inspect} and #{whole.inspect}" unless got == whole

  # Without --keep only the objects stay.
  B.capture(RbConfig.ruby, split, "--cg=#{codegen}", ir, lean = File.join(dir, 'lean'))
  left = Dir.children(lean).reject { |f| f.end_with?('.o') }
  raise "left beside the objects: #{left}" unless left == ['objects.txt']

  # A function more in the middle of the program leaves the other files as they were.
  text = File.binread(ir)
  at = text.index("\n(function ", text.bytesize / 2) + 1
  File.binwrite(more = File.join(dir, 'more.ir'), text.byteslice(0, at) + %[(function "mrbbc_added" (ret void) (params)\n  (return))\n] + text.byteslice(at..))
  sets = [ir, more].each_with_index.map do |file, i|
    out_dir = File.join(dir, "stable#{i}")
    B.capture(RbConfig.ruby, split, '--chunk-bytes=50000', file, out_dir)
    Dir.children(out_dir).grep(/\Ac_.*\.ssa\z/).to_h { |f| [f, File.binread(File.join(out_dir, f))] }
  end
  changed = sets[1].count { |f, body| sets[0][f] != body }
  raise "a function more changed #{changed} of #{sets[1].length} files" unless sets[0].length > 8 && changed <= 2

  # An alias is the driver's work on the assembly: refused, not dropped.
  File.binwrite(aliased = File.join(dir, 'alias.ir'), File.binread(more) + %[(alias "mrbbc_other_name" "mrbbc_added" function)\n])
  _, err, st = Open3.capture3(RbConfig.ruby, split, aliased, File.join(dir, 'alias'))
  raise "an alias: status #{st.exitstatus}, #{err}" unless st.exitstatus == 3 && err.include?('refused')
end
puts 'pathb-qbe-split: the program prints what the whole-module IL does'
