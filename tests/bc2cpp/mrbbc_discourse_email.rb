#!/usr/bin/env ruby
# Pinned Discourse email text helpers; address validation and the unused Mail dependency are explicit fixtures.
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
upstream = File.join(root, 'tests/mrbbc/discourse/upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse pin changed' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
email_path = File.join(upstream, 'email.rb')
raise 'email snapshot changed' unless Digest::SHA256.file(email_path).hexdigest == manifest.fetch('files').fetch('email.rb')
if ENV['DISCOURSE_CHECKOUT']
  raise 'upstream email source differs' unless File.binread(File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/email.rb')) == File.binread(email_path)
end
parsed = Prism.parse(File.read(email_path))
raise 'email snapshot did not parse' unless parsed.success?
definitions = {}
queue = [parsed.value]
until queue.empty?
  node = queue.shift
  definitions[node.name] = node.location.slice if node.is_a?(Prism::DefNode)
  queue.concat(node.compact_child_nodes)
end
methods = %i[is_valid? downcase obfuscate obfuscate_part cleanup_alias]
native = "# frozen_string_literal: true\nmodule Email\n" + methods.map { |name| definitions.fetch(name) }.join("\n") + "\nend\n"
support = <<~'RUBY'
  class EmailAddressValidator
    def self.valid_value?(email)
      $fixture_email_seen = true
      $fixture_email_valid
    end
  end
RUBY
entry = <<~'RUBY'
  $fixture_email_valid = ARGV[3] != "invalid"
  $fixture_email_seen = false
  input = if ARGV[1] == "nil"
    nil
  elsif ARGV[1] == "integer"
    7
  elsif ARGV[1] == "false"
    false
  elsif ARGV[1] == "true"
    true
  else
    ARGV[2]
  end
  input.freeze if ARGV[4] == "frozen"
  result = if ARGV[0] == "downcase"
    Email.downcase(input)
  elsif ARGV[0] == "obfuscate"
    Email.obfuscate(input)
  elsif ARGV[0] == "cleanup"
    Email.cleanup_alias(input)
  else
    Email.obfuscate_part(input)
  end
  $stdout.write(result.nil? ? "<nil>" : result.to_s)
  if ARGV[0] == "downcase"
    # Observe the result type, original input and validation guard as well as the converted text.
    $stdout.write("\0" + result.class.to_s + "\0" + (input.nil? ? "<nil>" : input.to_s))
    $stdout.write($fixture_email_seen ? "\0validated" : "\0guarded")
  end
  0
RUBY
cases = ['', 'a', 'ab', 'abc', 'abcd', 'abcde', 'abcdefghi'].map { |part| ['part', 'string', part] }
['', 'Alice', 'Alice: <Example>, "User"', 'a:b<c>d,e"f', '日本語: <表示名>', "line\nbreak"].each do |name|
  cases << ['cleanup', 'string', name]
end
cases << ['cleanup', 'nil']
%w[a@b.co ab@cd.com abc@abcd.example abcde@abcdef.example.com alice+tag@sub.domain.example user@localhost].each do |email|
  cases << ['obfuscate', 'string', email]
  cases << ['obfuscate', 'string', email, 'invalid']
end
cases.concat([['obfuscate', 'nil'], ['obfuscate', 'integer'], ['obfuscate', 'false'], ['obfuscate', 'string', 'not-an-email', 'invalid']])
['', 'ALICE@EXAMPLE.COM', 'Alice+Tag@Sub.Example.COM', 'already@lower.example',
 'NOT-AN-ADDRESS', " A@B.EXAMPLE\t", '日本語@EXAMPLE.COM', '"Quoted.Name"@EXAMPLE.COM'].each do |email|
  %w[valid invalid].each do |validity|
    %w[mutable frozen].each do |state|
      cases << ['downcase', 'string', email, validity, state]
    end
  end
end
%w[nil integer false true].each do |type|
  %w[valid invalid].each { |validity| cases << ['downcase', type, '', validity] }
end
checks = 0
primitive_checks = 0
Dir.mktmpdir('mrbbc-discourse-email') do |dir|
  File.write(File.join(dir, 'mail.rb'), "# Mail parsing is not called by these tests.\n")
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "$LOAD_PATH.unshift(#{dir.dump})\n" + support + "require #{email_path.dump}\n" + entry)
  program = File.join(dir, 'program.rb')
  File.write(program, support + native + entry)
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "email reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "email-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "email #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
  %w[str_rpartition str_bytesize array_map_bang array_map_bang_mutation core_string_class].each do |name|
    source = File.join(root, "tests/mrbbc/lower/#{name}.rb")
    lines = File.readlines(source)
    printable = File.join(dir, "#{name}.rb")
    File.write(printable, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
    want = source.sub(/\.rb\z/, '.want')
    if File.file?(want)
      # Receiver mutation follows the pinned mruby's cached-length map!, not MRI's live-length variant.
      expected_output = File.binread(want).strip
    else
      expected_output, err, status = Open3.capture3(RbConfig.ruby, printable)
      raise "#{name} reference failed: #{err}" unless status.success? && err.empty?
    end
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [printable], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected_output.b
        primitive_checks += 1
      end
    end
  end
  %w[8 4 16].each do |value|
    { 'array_map_bang_frozen' => 'FrozenError', 'str_rpartition_type' => 'TypeError', 'str_bytesize_receiver' => 'NoMethodError',
      'core_string_new' => 'NotImplementedError', 'core_string_subclass' => 'NotImplementedError' }.each do |name, error_class|
      exe = ScriptWorldMrbbcBuild.build(sources: [File.join(root, "tests/mrbbc/lower/rterr/#{name}.rb")], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "#{name}: #{out} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error_class})")
      primitive_checks += 1
    end
    %w[array_map_bang_no_block array_map_bang_arity str_rpartition_arity str_bytesize_arity].each do |name|
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      '--backend=mrbbc', "--mrbbc-value=#{value}", File.join(root, "tests/mrbbc/lower/err/#{name}.rb"))
      raise "#{name} must refuse: #{out} #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      primitive_checks += 1
    end
  end
end
puts "Discourse email helpers: #{cases.size} cases, #{checks} differential checks passed"
puts "Email primitives: #{primitive_checks} differential/error/refusal checks passed"
