#!/usr/bin/env ruby
# frozen_string_literal: true

# The units of a recorded boot name the constants and class variables of the class a string was evaluated in
# (scripts/eval_unit_scope.rb). tests/mrbbc/eval_scope/shop.rb's strings, recorded under CRuby as the units test records them,
# are rewritten, compiled before the program, and must print what CRuby prints. Its last string defines a constant: it is
# refused as a unit, and the native run raises NotImplementedError for it.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_eval_scope.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/eval_unit_scope'
require_relative '../../scripts/mrbbc-eval-units'

root = File.expand_path('../..', __dir__)
tool = File.join(root, 'scripts/mrbbc-eval-units.rb')
program = File.join(root, 'tests/mrbbc/eval_scope/shop.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

scope = ConstantScope.new([program], { 'Shop::Item' => %w[Shop::Item Shop::Helper Shop::Base Object] })
# (a line inside Shop: the scopes around the class_eval call come after the class)
inside = File.readlines(program).index { |l| l.include?('OUTER = ') } + 1
{ 'def a = OUTER' => 'def a = ::Shop::OUTER', 'def a = String' => 'def a = String', 'def a = ::LIMIT' => 'def a = ::LIMIT',
  'def a = "é#{LIMIT}"' => 'def a = "é#{::Shop::Item::LIMIT}"', 'def a = Row::X' => 'def a = ::Shop::Item::Row::X',
  '@@n = @@m + 1' => '::Shop::Item.class_variable_set(:@@n, (::Shop::Item.class_variable_get(:@@m) + 1))' }.each do |code, want|
  got = scope.rewrite(code, 'Shop::Item', program, inside)
  raise "rewrite of #{code}: #{got}, want #{want}" unless got == want
end
['X = 1', 'class Y; end', 'module Y; end', 'X ||= 1', '@@n ||= 1', 'def a = __LINE__'].each do |code|
  scope.rewrite(code, 'Shop::Item', program, inside)
  raise "rewrite of #{code}: accepted"
rescue ConstantScope::Unsupported
  nil
end

# A class without a name: a constant of its named ancestors, then a top-level one; what the recorder did not say, or a constant of an
# unnamed ancestor, is not decided
anonymous = { 'ancestors' => %w[Shop::Helper Shop::Base Object], 'constants' => %w[LOCAL] }
nested = { 'Shop::Helper' => 'def a = [::Shop::OUTER, String]', 'Object' => 'def a = [OUTER, String]' }
{ inside => nested['Shop::Helper'], 1 => nested['Object'] }.each do |line, want|
  got = scope.rewrite('def a = [OUTER, String]', nil, program, line, anonymous)
  raise "anonymous rewrite at #{line}: #{got}, want #{want}" unless got == want
end
got = scope.rewrite('def a = OUTER', nil, program, 1, { 'ancestors' => %w[Shop Object], 'constants' => [] })
raise "anonymous rewrite of an ancestor's constant: #{got}" unless got == 'def a = ::Shop::OUTER'
[['def a = LOCAL', anonymous], ['def a = OUTER', nil]].each do |code, known|
  scope.rewrite(code, nil, program, 1, known)
  raise "anonymous rewrite of #{code}: accepted"
rescue ConstantScope::Unsupported
  nil
end
# Action View's method names hold digits of the run
{ "  def _a_b_html_erb__12_34(local_assigns, output_buffer, &_)\nend" => "def _a_b_html_erb(local_assigns, output_buffer, &_)\nend",
  "def _a_erb___12_34(local_assigns, output_buffer)\nend" => "def _a_erb(local_assigns, output_buffer)\nend",
  "def _a_erb__12_34(x)\nend" => nil, "def a(local_assigns, output_buffer)\nend" => nil }.each do |code, want|
  raise "view_code of #{code}: #{view_code(code).inspect}" unless view_code(code) == want
end

# Kernel#eval's strings are units when they do not depend on the call's binding
Dir.mktmpdir('mrbbc-eval-plain') do |dir|
  file = File.join(dir, 'plain.rb')
  File.write(file, "module Shop\n  A = eval(CODE)\n  B = eval(CODE, binding, 'x')\n  C = eval(CODE, other)\nend\nD = eval(CODE)\n")
  plain = ConstantScope.new([program, file], {})
  { ["''", 2] => "''", ['{ a: ->(n) { n + 1 } }', 3] => '{ a: ->(n) { n + 1 } }', ['[OUTER, String]', 2] => '[::Shop::OUTER, String]',
    ['OUTER', 6] => 'OUTER', ["o = +''; o << 'x'; o", 4] => "o = +''; o << 'x'; o" }.each do |(code, line), want|
    got = plain.rewrite_plain(code, file, line)
    raise "plain rewrite of #{code}: #{got}, want #{want}" unless got == want
  end
  [['OUTER', 4], ['def m = 1', 4], ["''", 5], ['x', 2], ['x + 1', 2], ['helper(1)', 2], ['self', 2], ['@a', 2], ['1 +', 2], ['Y = 1', 2], ['__FILE__', 2]].each do |code, line|
    plain.rewrite_plain(code, file, line)
    raise "plain rewrite of #{code} at #{line}: accepted"
  rescue ConstantScope::Unsupported
    nil
  end
end

checks = 0
Dir.mktmpdir('mrbbc-eval-scope') do |dir|
  units = File.join(dir, 'units.json')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'discover', program, '-o', units)
  raise "discover: #{err}" unless st.success?

  refused = 0
  kept = JSON.parse(File.read(units)).select do |u|
    u['body'] = scope.rewrite(u['code'], u['class'], program, 1)
  rescue ConstantScope::Unsupported
    refused += 1
    false
  end
  raise "#{refused} strings refused, want 1" unless refused == 1

  File.write(units, JSON.generate(kept))
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', units, '-o', unit_rb)
  raise "generate: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, "shop-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless
        st.success? && err.empty? && out == expected
      checks += 1
    end
  end
end

# a string of several methods is a unit for each, which another order or choice of them finds; one without a unit defines none
{ 'def a = 1' => 1, 'def a; 1; end;def b; 2; end' => 2, 'def a; 1; end;def b; ";def c"; end' => 1, 'def a; 1; end;def self.b; 2; end' => 1,
  'x;def a; 1; end' => 1, 'def a; 1; end;def b; 2;' => 1 }.each do |code, count|
  got = ConstantScope.method_parts(code)
  raise "parts of #{code}: #{got}" unless got.size == count && (count > 1 || got == [code])
end
Dir.mktmpdir('mrbbc-eval-parts') do |dir|
  program = File.join(root, 'tests/mrbbc/eval_scope/parts.rb')
  code = 'def one(...); :one; end;def two(a); [:two, a]; end;def three; 3; end'
  units = ConstantScope.method_parts(code).map { |part| { 'kind' => 'class_eval', 'class' => 'Parts', 'anon' => 0, 'code' => part } }
  File.write(File.join(dir, 'units.json'), JSON.generate(units))
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', File.join(dir, 'units.json'), '-o', unit_rb)
  raise "generate: #{err}" unless st.success?
  expected, err, st = Open3.capture3(RbConfig.ruby, program)
  raise "reference: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, "parts-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "parts layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless
        st.success? && err.empty? && out == expected
      checks += 1
    end
    out, err, st = Open3.capture3(exe, 'unseen')
    raise "parts with an unseen method: #{out}#{err}" unless st.success? && out == "NotImplementedError\nfalse\n"
    checks += 1
  end
end

# A string of whole modules evaluated in anonymous ones: a copy for each receiver of the recorded boot, and no more
{ 'module A; end' => %w[A], "require 'x'\nmodule A; end\nclass B; end\nC = 1\nA::D.class_eval { }" => %w[A B C],
  "module A; end\nputs 1" => nil, 'module A::B; end' => nil, 'def a = 1' => nil, '' => nil }.each do |code, want|
  got = ConstantScope.definitions_only(code)
  raise "definitions of #{code}: #{got.inspect}, want #{want.inspect}" unless got == want
end
Dir.mktmpdir('mrbbc-eval-anonymous') do |dir|
  program = File.join(root, 'tests/mrbbc/eval_scope/anonymous.rb')
  code = File.read(program)[/<<~RUBY\n(.*?)^RUBY$/m, 1].gsub(/^  /, '')
  unit = { 'kind' => 'class_eval', 'class' => nil, 'anon' => nil, 'code' => code, 'body' => ConstantScope.with_file(code, '/srv/tool.rb'),
           'homes' => [1, 2], 'names' => ConstantScope.definitions_only(code) }
  # (Faraday's Options.memoized: the source reads the caller's local, the name it defines)
  local = "  remove_method(key) if method_defined?(key, false)\n  def user() 1; end\n"
  File.write(File.join(dir, 'units.json'), JSON.generate([unit, { 'kind' => 'class_eval', 'class' => 'Object', 'anon' => 0, 'code' => local }]))
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', File.join(dir, 'units.json'), '-o', unit_rb)
  raise "generate: #{err}" unless st.success?
  raise "the caller's local is not spelled out" unless File.read(unit_rb).include?('remove_method(:user) if method_defined?(:user, false)')
  expected, err, st = Open3.capture3(RbConfig.ruby, program)
  raise "reference: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, "anonymous-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "anonymous layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless
        st.success? && err.empty? && out == expected
      checks += 1
    end
    out, err, st = Open3.capture3(exe, 'third')
    raise "a third copy: #{out}#{err}" unless st.success? && out == "#{expected}NotImplementedError\n"
    checks += 1
  end
end
# a class with a private constant in its path: its unit takes the class, and the runtime runs it in the class that evaluates the string
Dir.mktmpdir('mrbbc-eval-private') do |dir|
  program = File.join(root, 'tests/mrbbc/eval_scope/private.rb')
  paths, names = private_constants([program])
  raise "private constants: #{paths.keys} #{names.keys}" unless paths.keys == ['Outer::Hidden'] && names.keys == ['Generated']

  units = [['Outer::Hidden', 'def one = LIMIT', 'def one = ::Outer::LIMIT'], ['Outer::Generated', 'def two = 2', 'def two = 2']].map do |name, code, body|
    { 'kind' => 'class_eval', 'class' => name, 'anon' => 0, 'code' => code, 'body' => body, 'private' => true }
  end
  File.write(File.join(dir, 'units.json'), JSON.generate(units))
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', File.join(dir, 'units.json'), '-o', unit_rb)
  raise "generate: #{err}" unless st.success?
  expected, err, st = Open3.capture3(RbConfig.ruby, program)
  raise "reference: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, "private-#{value}"), value: value)
    out, err, st = Open3.capture3(exe)
    raise "private layout=#{value}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
    checks += 1
  end
end
puts "eval unit scope: #{checks} checks passed (2 layouts, default/stress GC)"
