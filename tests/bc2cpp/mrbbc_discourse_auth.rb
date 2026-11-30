#!/usr/bin/env ruby
# Actual pinned AuthenticationResults parsing and header filtering, with explicit input/configuration adapters.
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
snapshot = File.join(root, 'tests/mrbbc/discourse/upstream/authentication_results.rb')
manifest = JSON.parse(File.read(File.join(File.dirname(snapshot), 'manifest.json')))
raise 'Discourse pin changed' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
raise 'authentication snapshot changed' unless Digest::SHA256.file(snapshot).hexdigest == manifest.fetch('files').fetch(File.basename(snapshot))
if ENV['DISCOURSE_CHECKOUT']
  original = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/email/authentication_results.rb')
  raise 'upstream authentication source differs' unless File.binread(original) == File.binread(snapshot)
end
source = File.read(snapshot)
parsed = Prism.parse(source)
raise 'authentication source did not parse' unless parsed.success?
definitions = {}
queue = [parsed.value]
until queue.empty?
  node = queue.shift
  definitions[node.name] = node.location.slice if node.is_a?(Prism::DefNode)
  queue.concat(node.compact_child_nodes)
end
# Expand interpolated regex bindings with the reference interpreter; native Regexp interpolation is not claimed.
isolated = Module.new
isolated.module_eval(source, snapshot)
klass = isolated.const_get(:Email).const_get(:AuthenticationResults)
names = %i[CFWS VALUE VERSION KEYWORD NO_RESULT PAYLOAD METHODSPEC REASONSPEC RESINFO PROPSPEC]
native = "module Email\nclass AuthenticationResults\n"
native << "VERDICTS = #{klass.const_get(:VERDICTS).inspect}.freeze\n"
names.each do |name|
  regexp = klass.const_get(name)
  native << "#{name} = Regexp.new(#{regexp.source.dump}, #{regexp.options & 7})\n"
end
%i[initialize results verdict action calc_verdict parse_header].each { |name| native << definitions.fetch(name) << "\n" }
native << "end\nend\n"
([:VERDICTS] + names).each { |name| native << "#{name} = Email::AuthenticationResults::#{name}\n" }
reference_support = <<~'RUBY'
  class String
    def blank?
      empty? || /\A[[:space:]]*\z/.match?(self)
    end
  end
  class SiteSetting
    def self.email_in_authserv_id
      $fixture_authserv_id
    end
  end
RUBY
native_support = <<~'RUBY'
  # Entry headers are already Arrays; general Kernel#Array coercion is not exercised.
  def Array(headers)
    headers
  end
  class FixtureAuthservId
    def initialize(value)
      @value = value
    end
    def blank?
      @value.strip.empty?
    end
    def ==(value)
      @value == value
    end
  end
  class SiteSetting
    def self.email_in_authserv_id
      FixtureAuthservId.new($fixture_authserv_id)
    end
  end
RUBY
entry = <<~'RUBY'
  def auth_field(value)
    $stdout.write(value.nil? ? "n;" : "s#{value.bytesize}:#{value};")
  end
  def emit_auth_results(rows)
    auth_field(rows.size.to_s)
    rows.each do |row|
      auth_field(row[:authserv_id])
      auth_field(row[:resinfo].size.to_s)
      row[:resinfo].each do |info|
        auth_field(info[:method])
        auth_field(info[:result])
        auth_field(info[:reason])
        auth_field(info[:props].size.to_s)
        info[:props].each do |prop|
          auth_field(prop[:ptype])
          auth_field(prop[:property])
          auth_field(prop[:pvalue])
        end
      end
    end
  end
  $fixture_authserv_id = ARGV[0]
  headers = []
  i = 1
  while i < ARGV.size
    headers << ARGV[i]
    i += 1
  end
  parser = Email::AuthenticationResults.new(headers)
  emit_auth_results(parser.results)
  auth_field(parser.verdict.to_s)
  auth_field(parser.action.to_s)
  headers << "later.example; spf=fail smtp.mailfrom=later.example"
  $stdout.write("|again|")
  emit_auth_results(parser.results)
  # A later conflicting trusted result must not replace the memoized verdict/action.
  parser.results << { authserv_id: ARGV[0], resinfo: [{ method: "dmarc", result: "fail" }] }
  auth_field(parser.verdict.to_s)
  auth_field(parser.action.to_s)
  0
RUBY
headers = [
  ' example.org 1; none',
  "example.com;\n spf=pass smtp.mailfrom=example.net\n",
  'example.com; auth=pass (cram-md5) smtp.auth=sender@example.net; spf=pass smtp.mailfrom=example.net',
  'example.com; iprev=pass policy.iprev=192.0.2.200',
  'example.com; dkim=pass (good signature) header.d=example.com',
  'example.com; dkim=pass reason="good signature" header.i=@mail-router.example.net; dkim=fail reason="bad signature" header.i=@newyork.example.com',
  'foo.example.net (foobar) 1 (baz); dkim (Because I like it) / 1 (One yay) = (wait for it) fail policy (A dot can go here) . (like that) expired (this surprised me) = (as I was not expecting it) 1362471462',
  '"mx.google.com"; dkim=pass header.i=@email.example.com header.s=20111006 header.b="URn9MW+F" (comment); spf=pass smtp.mailfrom=foo@example.com; dmarc=pass header.from=email.example.com',
  'example.com; dmarc=fail reason=policy header.from="example.net"',
  'example.com; dkim=pass header.i="user@example.com" header.s="s1"',
  'example.com; none',
  'example.com; spf=fail smtp.mailfrom=bad.example; spf=pass smtp.mailfrom=good.example',
  'example.com; dkim=pass reason="a;b" header.d="example.com"',
  'example.com; dkim=pass header."d"="example.com"',
  'example.com; dkim=pass reason="" header.d=example.com',
  'example.com; dkim=pass header.""=""'
]
cases = headers.flat_map { |header| [['', header], ['example.com', header], ['untrusted.example', header]] }
cases.concat([[''], ['example.com'], ['', headers[0], headers[1], headers[7]], ['example.com', headers[0], headers[1], headers[7]], [" \t", headers[1]]])
cases << ['EXAMPLE.COM', headers[1]]
[
  'example.com; dmarc=pass',
  'example.com; DMARC=PASS',
  'example.com; DmArC=FaIl',
  'example.com; dmarc=gray',
  'example.com; dmarc=temperror',
  'example.com; dmarc=none; spf=fail; dkim=fail',
  'example.com; dmarc=pass; dmarc=fail',
  'example.com; dmarc=fail; dmarc=pass',
  'example.com; dmarc=unknown; dmarc=pass',
  'example.com; x-dmarc=fail; dmarc=pass'
].each do |header|
  cases << ['example.com', header]
  cases << ['', header]
end
cases << ['example.com', 'other.example; dmarc=fail', 'example.com; dmarc=pass']
cases << ['example.com', 'example.com; dmarc=pass', 'example.com; dmarc=fail']
checks = 0
iterator_checks = 0
Dir.mktmpdir('mrbbc-discourse-auth') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, reference_support + "require #{snapshot.dump}\n" + entry)
  program = File.join(dir, 'native.rb')
  File.write(program, native_support + native + entry)
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "authentication reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "auth-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "authentication #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
  %w[array_filter array_filter_map array_flat_map array_auth_queries].each do |name|
    source = File.join(root, "tests/mrbbc/lower/#{name}.rb")
    lines = File.readlines(source)
    printable = File.join(dir, "#{name}.rb")
    File.write(printable, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
    expected, err, status = Open3.capture3(RbConfig.ruby, printable)
    raise "#{name} reference failed: #{err}" unless status.success? && err.empty?
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [printable], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: #{out} #{err}" unless status.success? && err.empty? && out.b == expected.b
        iterator_checks += 1
      end
    end
  end
  %w[8 4 16].each do |value|
    %w[array_filter_no_block array_filter_arity array_filter_map_no_block array_filter_map_arity
       array_flat_map_no_block array_flat_map_arity array_max_arity array_max_block array_index_block].each do |name|
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      '--backend=mrbbc', "--mrbbc-value=#{value}", File.join(root, "tests/mrbbc/lower/err/#{name}.rb"))
      raise "#{name} must refuse: #{out} #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      iterator_checks += 1
    end
    { 'array_filter_block' => 'TypeError', 'array_filter_map_block' => 'TypeError',
      'array_flat_map_block' => 'TypeError', 'array_max_receiver' => 'NoMethodError',
      'array_index_receiver' => 'NoMethodError', 'array_index_arity' => 'ArgumentError',
      'array_flat_map_coercion' => 'NotImplementedError', 'array_max_comparison' => 'NotImplementedError' }.each do |name, error|
      exe = ScriptWorldMrbbcBuild.build(sources: [File.join(root, "tests/mrbbc/lower/rterr/#{name}.rb")], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "#{name} did not fail: #{out} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error})")
      iterator_checks += 1
    end
  end
end
puts "Discourse AuthenticationResults: #{cases.size} cases, #{checks} differential checks passed"
puts "Array verdict primitives: #{iterator_checks} differential/error/refusal checks passed"
