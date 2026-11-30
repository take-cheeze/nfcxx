#!/usr/bin/env ruby
# Compile actual pinned Discourse URL methods and compare with the unmodified upstream files under CRuby.
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
manifest.fetch('files').each do |name, sha|
  raise "Discourse fixture changed: #{name}" unless Digest::SHA256.file(File.join(upstream, name)).hexdigest == sha
end
if ENV['DISCOURSE_CHECKOUT']
  %w[git_url.rb browser_pageview_event_url_normalizer.rb].each do |name|
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(File.join(upstream, name))
  end
end

def extract(source, klass, name)
  parsed = Prism.parse(source)
  raise 'upstream source did not parse' unless parsed.success?
  queue = [parsed.value]
  until queue.empty?
    node = queue.shift
    return node.location.slice if node.is_a?(klass) && node.name == name
    queue.concat(node.compact_child_nodes)
  end
  raise "missing upstream definition: #{name}"
end

git = File.read(File.join(upstream, 'git_url.rb'))
normalizer = File.read(File.join(upstream, 'browser_pageview_event_url_normalizer.rb'))
native = "# frozen_string_literal: true\nmodule GitUrl\n"
native << extract(git, Prism::ConstantWriteNode, :SSH_REGEXP) << "\n"
# The singleton-class wrapper is adapted to an explicit singleton method; the method body is unchanged.
native << extract(git, Prism::DefNode, :normalize).sub('def normalize', 'def self.normalize') << "\nend\n"
native << "class BrowserPageviewEventUrlNormalizer\n"
tracking = extract(normalizer, Prism::ConstantWriteNode, :TRACKING_PARAMS)
raise 'unexpected tracking constant shape' unless tracking.start_with?('TRACKING_PARAMS = ') && tracking.end_with?('.to_set.freeze')
native << tracking.sub('TRACKING_PARAMS = ', 'TRACKING_PARAMS = FixtureSet.new(').sub('.to_set.freeze', ').freeze') << "\n"
%i[filter_query normalized_path].each { |name| native << extract(normalizer, Prism::DefNode, name) << "\n" }
native << "end\n"
# The runtime currently resolves unqualified method constants at Object, not at the lexical owner. Mirror the exact
# immutable fixture bindings; this tests method behavior, not general lexical-constant lookup or reassignment.
native << "SSH_REGEXP = GitUrl::SSH_REGEXP\n"
native << "TRACKING_PARAMS = BrowserPageviewEventUrlNormalizer::TRACKING_PARAMS\n"

cases = %w[git@github.com:discourse/discourse git@code.example.org:team/repo.git https://github.com/discourse/discourse
           https://github.com/discourse/discourse/ https://github.com/discourse/discourse.git
           https://example.com/project https://GitHub.com/team/repo ssh://git@example.com/repo invalid].map { |value| ['git', value] }
cases << ['git', '']
queries = ['', " \t\n", 'id=42&utm_source=x', 'utm_campaign=x&id=12345', 'utm_source=x',
           'id=1&id=2&ref_src=x', 'q=a%20b&x=+&fbclid=abc', 'UTM_source=keep&utm_source=drop',
           '=empty-key&&utm_source=x&flag', 'utm_source=x=y&token=a=b=c', 'utm_source',
           'utm_source=&id=42', '&id=42&&', 'q=%26%3D&mc_eid=x&blank=', 'q=日本語&utm_term=x',
           'utm_source=a&utm_medium=b&utm_campaign=c&utm_term=d&utm_content=e&fbclid=f&gclid=g&mc_cid=h&mc_eid=i&ref_src=j&_hsenc=k&_hsmi=l']
cases << ['query']
queries.each { |value| cases << ['query', value] }
cases << ['path']
['', '/', '///', '/topics///', '/path?x=y//', '/encoded%2F///', 'relative///', '/日本語///'].each { |value| cases << ['path', value] }
checks = 0
iterator_checks = 0
Dir.mktmpdir('mrbbc-discourse') do |dir|
  adapter = File.join(dir, 'native.rb')
  File.write(adapter, native)
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "require #{File.join(fixtures, 'support.rb').dump}\n" +
                       "require #{File.join(upstream, 'git_url.rb').dump}\n" +
                       "require #{File.join(upstream, 'browser_pageview_event_url_normalizer.rb').dump}\n" +
                       File.read(File.join(fixtures, 'entry.rb')))
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "upstream reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [File.join(fixtures, 'native_support.rb'), adapter, File.join(fixtures, 'entry.rb')],
                                      output: File.join(dir, "discourse-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "Discourse #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
  reject_fixture = File.read(File.join(root, 'tests/mrbbc/lower/array_reject.rb'))
  lines = reject_fixture.lines
  reject_program = File.join(dir, 'reject.rb')
  File.write(reject_program, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
  expected, error, status = Open3.capture3(RbConfig.ruby, reject_program)
  raise "reject reference failed: #{error}" unless status.success?
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [reject_program], output: File.join(dir, "reject-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, result = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "reject layout=#{value} GC=#{threshold.inspect}: #{out} #{err}" unless result.success? && err.empty? && out.b == expected.b
      iterator_checks += 1
    end
    %w[array_reject_no_block array_reject_arity].each do |name|
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, result = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      '--backend=mrbbc', "--mrbbc-value=#{value}",
                                      File.join(root, "tests/mrbbc/lower/err/#{name}.rb"))
      raise "#{name} must refuse: #{out} #{err}" unless result.exitstatus == 3 && out.empty? && err.include?('refused:')
      iterator_checks += 1
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [File.join(root, 'tests/mrbbc/lower/rterr/array_reject_block.rb')],
                                      output: File.join(dir, "reject-error-#{value}"), value: value)
    out, err, result = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
    raise "invalid reject block did not fail: #{out} #{err}" unless result.exitstatus == 1 && out.empty? && err.include?('(TypeError)')
    iterator_checks += 1
  end
end
puts "Discourse URL helpers: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
puts "Array#reject: #{iterator_checks} differential/error/refusal checks passed"
