#!/usr/bin/env ruby
# Pinned Email.extract_parts control flow, with explicit Mail/decoded-part fixtures (no MIME parsing).
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
snapshot = File.join(root, 'tests/mrbbc/discourse/upstream/email.rb')
manifest = JSON.parse(File.read(File.join(File.dirname(snapshot), 'manifest.json')))
raise 'Discourse pin changed' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
raise 'email snapshot changed' unless Digest::SHA256.file(snapshot).hexdigest == manifest.fetch('files').fetch(File.basename(snapshot))
if ENV['DISCOURSE_CHECKOUT']
  raise 'upstream email source differs' unless File.binread(File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/email.rb')) == File.binread(snapshot)
end
parsed = Prism.parse(File.read(snapshot))
raise 'email snapshot did not parse' unless parsed.success?
queue = [parsed.value]
method = nil
until queue.empty?
  node = queue.shift
  method = node.location.slice if node.is_a?(Prism::DefNode) && node.name == :extract_parts
  queue.concat(node.compact_child_nodes)
end
raise 'missing extract_parts' unless method
support = <<~'RUBY_SOURCE'
  class FixtureDecodedPart
    def initialize(label, value)
      @label = label
      @value = value
    end
    def decoded
      $fixture_calls << @label
      @value
    end
  end
  class Mail
    def initialize(raw)
      @raw = raw
    end
    def multipart?
      $fixture_calls << "multipart;"
      @raw == "multipart"
    end
    def text_part
      $fixture_calls << "text_part;"
      $fixture_text
    end
    def html_part
      $fixture_calls << "html_part;"
      $fixture_html
    end
    def content_type
      $fixture_calls << "type;"
      $fixture_type
    end
    def decoded
      $fixture_calls << "main_decode;"
      $fixture_decoded
    end
  end
  def fixture_value(kind, value)
    if kind == "nil"
      nil
    elsif kind == "false"
      false
    elsif kind == "integer"
      7
    elsif kind == "nul"
      "a\0b"
    else
      value
    end
  end
  def fixture_part(kind, value, label)
    kind == "absent" ? nil : FixtureDecodedPart.new(label, fixture_value(kind, value))
  end
  def emit_part(value)
    if value.nil?
      $stdout.write("n;")
    else
      text = value.to_s
      $stdout.write("#{value.class}:#{text.bytesize}:#{text};")
    end
  end
RUBY_SOURCE
entry = <<~'RUBY_SOURCE'
  $fixture_calls = ""
  $fixture_type = fixture_value(ARGV[1], ARGV[2])
  $fixture_decoded = fixture_value(ARGV[3], ARGV[4])
  $fixture_text = fixture_part(ARGV[5], ARGV[6], "text_decode;")
  $fixture_html = fixture_part(ARGV[7], ARGV[8], "html_decode;")
  values = Email.extract_parts(ARGV[0])
  values.each { |value| emit_part(value) }
  $stdout.write($fixture_calls)
  0
RUBY_SOURCE
cases = []
['text/plain', 'text/html', 'text/html; charset=UTF-8', 'TEXT/HTML', '', 'application/text/htmlish', 'text/htm'].each do |type|
  %w[string nil false integer nul].each do |kind|
    cases << ['single', 'string', type, kind, '<p>日本語</p>', 'absent', '', 'absent', '']
  end
end
%w[nil false integer].each { |kind| cases << ['single', kind, '', 'string', 'body', 'absent', '', 'absent', ''] }
%w[absent nil string nul].each do |text|
  %w[absent nil string nul].each do |html|
    cases << ['multipart', 'string', 'text/html', 'string', 'unused', text, '日本語 text', html, '<p>HTML</p>']
  end
end
checks = 0
primitive_checks = 0
Dir.mktmpdir('mrbbc-discourse-parts') do |dir|
  File.write(File.join(dir, 'mail.rb'), "# Mail and decoded parts are explicit fixtures.\n")
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "$LOAD_PATH.unshift(#{dir.dump})\n" + support + "require #{snapshot.dump}\n" + entry)
  native = File.join(dir, 'native.rb')
  File.write(native, support + "module Email\n#{method}\nend\n" + entry)
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "parts reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  lines = File.readlines(File.join(root, 'tests/mrbbc/lower/str_substring.rb'))
  primitive = File.join(dir, 'substring.rb')
  File.write(primitive, support + lines[0...-1].join + "(#{lines.last.strip}).each { |value| emit_part(value) }\n0\n")
  primitive_expected, err, status = Open3.capture3(RbConfig.ruby, primitive)
  raise "substring reference failed: #{err}" unless status.success? && err.empty?
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [native], output: File.join(dir, "parts-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "parts #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [primitive], output: File.join(dir, "substring-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "substring layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == primitive_expected.b
      primitive_checks += 1
    end
  end
end
puts "Discourse email parts: #{cases.size} cases, #{checks} differential checks passed"
puts "String substring indexing: #{primitive_checks} differential checks passed"
