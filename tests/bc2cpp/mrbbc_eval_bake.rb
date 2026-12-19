#!/usr/bin/env ruby
# frozen_string_literal: true

# class_eval of a String baked at build time (docs/notes/discourse-closed-world-audit.md, "String eval from compiled units").
# For each program of tests/mrbbc/eval_bake: the units of the strings its boot evaluated are found in nfcast-rb (mrbbc-eval-units.rb
# discover --interp) and compiled with it; the boot runs once, at build time, up to the entry method `run` (mrbbc-world-image.rb)
# and the program starts from that world image. The native program's output must be CRuby's, minus the boot's own output (the
# boot ran at build time), so the evals do not run at start-up. The same program built without the image runs the boot and
# prints it. Value layout 8 only: the image is taken in nfcast-rb's layout (scripts/mrbbc-world-image.rb); another layout takes it
# from the compiled program. Default and stress GC.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_eval_bake.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
tool = File.join(root, 'scripts/mrbbc-eval-units.rb')
image = File.join(root, 'scripts/mrbbc-world-image.rb')

def run!(*cmd, **opts)
  out, err, st = Open3.capture3(*cmd, **opts)
  raise "#{cmd.join(' ')}:\n#{out}#{err}" unless st.success?

  out
end

checks = 0
Dir.mktmpdir('mrbbc-eval-bake') do |dir|
  Dir[File.join(root, 'tests/mrbbc/eval_bake/*.rb')].sort.each do |program|
    name = File.basename(program, '.rb')
    units_json = File.join(dir, "#{name}.json")
    units_rb = File.join(dir, "#{name}_units.rb")
    combined = File.join(dir, "#{name}_combined.rb")
    run!(RbConfig.ruby, tool, 'discover', '--interp', program, '-o', units_json)
    run!(RbConfig.ruby, tool, 'generate', units_json, '-o', units_rb)
    File.write(combined, File.read(units_rb) + File.read(program))

    reference = run!(RbConfig.ruby, program)
    boot_free = reference.sub("boot\n", '')
    raise "#{name}: the program has no boot line to skip" if boot_free == reference

    ir = File.join(dir, "#{name}.ir")
    embed = File.join(dir, "#{name}_img.c")
    run!(RbConfig.ruby, image, combined, '-o', File.join(dir, "#{name}.img"), '--entry', 'run', '--ir', ir, '--embed', embed)

    baked = ScriptWorldMrbbcBuild.build(sources: [combined], output: File.join(dir, "#{name}-baked"), value: '8', ir: ir,
                                        extra_c: [embed])
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, baked)
      raise "#{name} baked GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{boot_free}" unless
        st.success? && err.empty? && out == boot_free
      checks += 1
    end
    plain = ScriptWorldMrbbcBuild.build(sources: [combined], output: File.join(dir, "#{name}-plain"), value: '8')
    out, err, st = Open3.capture3(plain)
    raise "#{name} without the image:\n#{out}#{err}" unless st.success? && out == reference
    checks += 1
  end
end
puts "class_eval of a String baked at build time: #{checks} checks passed (boot skipped at start-up, layout 8, default/stress GC)"
