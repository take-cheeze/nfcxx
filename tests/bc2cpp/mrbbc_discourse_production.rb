#!/usr/bin/env ruby
# Production-mode coverage: compile the overlay-patched Discourse anonymous cache key builder through mrbbc and compare it
# with the pristine upstream builder, which CRuby generates with eval. The overlay (worlds/discourse/overlay/0002) is what a
# production discovery build runs. The method under test is extracted from the patched file with Prism, unchanged. The
# patched file's class-variable guard (@@compiled, @@cache_key_segments) is outside mrbbc's lowering and is not compiled.
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
pristine = File.join(root, 'tests/mrbbc/overlay/fixtures/anonymous_cache.rb')
patch = File.join(root, 'worlds/discourse/overlay/0002-anonymous-cache-key-static.patch')
entry = File.join(root, 'tests/mrbbc/discourse/production/entry.rb')
helper_src = File.join(root, 'tests/mrbbc/discourse/production/key_helper.rb')

# Each case gives the twelve key_* values in segment order: m c o d b t ca l lat cm cs ds. The entry decodes "nil", "true",
# "false" and "<empty>" as literals; any other token is a String, so the cases exercise interpolation of text.
cases = [
  %w[false false false false false 1,2 gzip en false none 0 0],
  %w[true true true true true 1,2,3 br fr true dark 4 5],
  %w[nil nil nil nil nil nil nil nil nil nil nil nil],
  %w[false true nil false true <empty> gzip ja false light 1 2],
  %w[true false false true false 7 none zh-CN false none 0 0],
  ['false', 'false', 'false', 'false', 'false', 'a|b=c', 'x', 'y', 'z', '=', '|', 'k=v'],
  ['true', 'false', 'false', 'false', 'false', '日本語', 'gzip', 'ko', 'false', 'dark', '99', '100'],
  %w[false false false false false , , , , , , ,]
]

def extract_def(source, name)
  parsed = Prism.parse(source)
  raise 'patched source did not parse' unless parsed.success?
  queue = [parsed.value]
  until queue.empty?
    node = queue.shift
    return node.location.slice if node.is_a?(Prism::DefNode) && node.name == name.to_sym
    queue.concat(node.compact_child_nodes)
  end
  raise "missing patched definition: #{name}"
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-production') do |dir|
  # The production file: the pristine upstream fixture with the overlay applied, exactly as scripts/world-overlay.sh does.
  patched_dir = File.join(dir, 'patched')
  File.join(patched_dir, 'lib/middleware').then { |d| require 'fileutils'; FileUtils.mkdir_p(d) }
  File.write(File.join(patched_dir, 'lib/middleware/anonymous_cache.rb'), File.read(pristine))
  abort 'overlay 0002 does not apply to the pinned fixture' unless system('patch', '-p1', '-F0', '-s', '-d', patched_dir, in: patch)
  production = File.join(patched_dir, 'lib/middleware/anonymous_cache.rb')

  reference = File.join(dir, 'reference.rb')
  # The reference runs the upstream entry path (build_cache_key, eval-generated builder under CRuby).
  File.write(reference, "#{File.read(pristine)}\n#{File.read(helper_src)}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "upstream reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  builder = extract_def(File.read(production), '__compiled_key_builder')
  native_program = File.join(dir, 'native.rb')
  # The native program calls the overlay's static builder directly; the class-variable entry point is not lowered.
  native_entry = File.read(entry).sub('build_cache_key(', '__compiled_key_builder(')
  File.write(native_program, "module Middleware\nclass AnonymousCache\n#{builder}\nend\nend\n" \
                             "#{File.read(helper_src)}\n#{native_entry}")
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [native_program], output: File.join(dir, "production-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "production key #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse production anonymous cache key: #{cases.size} cases, #{checks} differential checks passed " \
     '(overlay 0002 applied, 3 layouts, default/stress GC)'
