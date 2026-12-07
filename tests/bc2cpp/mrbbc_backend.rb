#!/usr/bin/env ruby
# frozen_string_literal: true

# bc2cpp's standalone mrbbc route: actual lowering and runtime execution, plus refusal/CLI isolation.
# scripts/setup-mrbbc.sh and scripts/setup-qbe.sh build the two tools; no C mrbc or mruby interpreter is needed.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/bc2cpp/backend'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('../..', __dir__)
onig, onig_status = Open3.capture2(File.join(root, 'tests/mrbbc/runtime/onigmo.sh'))
abort 'onigmo.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")
entry = File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb')
lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(root, 'build/mrbbc/mrbbc_lower'))
qbe = ENV.fetch('QBE', File.join(root, 'build/qbe/qbe'))
abort 'run scripts/setup-mrbbc.sh first' unless File.executable?(lower)
abort 'run scripts/setup-qbe.sh first (or set QBE)' unless File.executable?(qbe)

checks = 0
check = lambda do |message, condition|
  raise message unless condition

  checks += 1
end
%w[cpp mrbbc].each do |name|
  argv = ["--backend=#{name}", 'one.rb', 'two.rb']
  check.call('backend selector changes the source list', Bc2cppBackend.take_argv!(argv) == name && argv == %w[one.rb two.rb])
end
argv = ['one.rb']
check.call('the default backend is C++', Bc2cppBackend.take_argv!(argv) == 'cpp' && argv == ['one.rb'])

Dir.mktmpdir('bc2cpp-mrbbc') do |dir|
  # The backend needs no world signature files, native metadata, external mrbc, or inherited C++ controls.
  env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
           .to_h { |key| [key, nil] }
  env.merge!('BC2CPP_WORLD_ROOT' => File.join(dir, 'no-world'), 'BC2CPP_NO_MRBC' => '1',
             'BC2CPP_MRBBC_LOWER' => lower, 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'fixture')
  source = File.join(dir, 'input $(touch injected).rb')
  File.write(source, "def twice(x); x * 2; end\ntwice(21)\n")
  run = lambda do |args, overrides = {}|
    Open3.capture3(env.merge(overrides), RbConfig.ruby, entry, *args, chdir: dir)
  end
  build_and_run = lambda do |ir, value, name, expected_status = 0|
    ir_path = File.join(dir, "#{name}.ir")
    File.write(ir_path, ir)
    ssa, error, status = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), ir_path)
    check.call("IR emission failed: #{error}", status.success?)
    ssa_path = File.join(dir, "#{name}.ssa")
    File.write(ssa_path, ssa)
    asm, error, status = Open3.capture3(qbe, ssa_path)
    check.call("QBE failed: #{error}", status.success?)
    asm_path = File.join(dir, "#{name}.s")
    File.write(asm_path, asm)
    binary = File.join(dir, name)
    cc = ENV.fetch('CC', 'cc')
    cflags = ['-std=c99', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_THRESHOLD=1', "-I#{onig_inc}"]
    runtime = begin
      MrbbcRuntimeCache.object(cc, 'mrbrt.c', cflags)
    rescue MrbbcRuntimeCache::Error => e
      check.call("runtime build failed: #{e.message}", false)
    end
    _, error, status = Open3.capture3(cc, *cflags, asm_path, runtime,
      File.join(root, 'tests/mrbbc/runtime/driver.c'), onig_lib, '-lm', '-o', binary)
    check.call("runtime link failed: #{error}", status.success?)
    output, error, status = Open3.capture3(binary)
    check.call("runtime status #{status.exitstatus}, expected #{expected_status}: #{error}", status.exitstatus == expected_status)
    expected_status == 0 ? output : error
  end

  %w[8 4 16].each do |value|
    output, error, status = run.call(['--backend=mrbbc', "--mrbbc-value=#{value}", source])
    check.call("lowering failed: #{error}", status.success? && output.start_with?('(ir-module '))
    direct, error, status = Open3.capture3(lower, "--value=#{value}", File.join(dir, 'fixture.mrb'))
    check.call("adapter differs from mrbbc: #{error}", status.success? && direct == output)
    check.call("wrong result for layout #{value}", build_and_run.call(output, value, "method#{value}") == "42\n")
  end
  check.call('a filename was executed by a shell', !File.exist?(File.join(dir, 'injected')))

  first = File.join(dir, 'class.rb')
  second = File.join(dir, 'use.rb')
  File.write(first, "class Counter\n  def initialize(n); @n = n; end\n  def step(x); @n = @n + x; end\nend\ndef visit\n  yield 1\n  yield 2\n  yield 3\nend\n")
  File.write(second, "c = Counter.new(4)\ntotal = 0\nvisit { |x| total = total + c.step(x) }\n[total, c.step(0)]\n")
  output, error, status = run.call(['--backend', 'mrbbc', '--mrbbc-value', '8', first, second])
  check.call("multi-file lowering failed: #{error}", status.success?)
  check.call('multi-file class/block/GC result differs', build_and_run.call(output, '8', 'classes') == "[22, 10]\n")

  # Compile the real driver class unchanged, with a separate entry harness. The reference runs the same source and
  # harness on CRuby; normalize strings to bytes to match mrbbc's documented byte-string inspect format.
  binary_values = lambda do |value|
    value.is_a?(String) ? value.b : value.is_a?(Array) ? value.map { |v| binary_values.call(v) } :
      value.is_a?(Hash) ? value.to_h { |k, v| [binary_values.call(k), binary_values.call(v)] } : value
  end
  # mruby 4 uses `{key: value, "key" => value}`; CRuby versions differ in Hash#inspect spelling.
  inspect_form = lambda do |value|
    case value
    when Array then '[' + value.map { |item| inspect_form.call(item) }.join(', ') + ']'
    when Hash
      '{' + value.map { |key, item|
        (key.is_a?(Symbol) ? "#{key}: " : inspect_form.call(key) + ' => ') + inspect_form.call(item)
      }.join(', ') + '}'
    else binary_values.call(value).inspect
    end
  end
  # The runtime prints a String's byte escapes in CRuby's upper case (\xFF), so CRuby's inspect is compared unchanged.
  inspect_bytes = ->(value) { inspect_form.call(value) + "\n" }
  driver_source = File.join(root, 'scripts/nfcxx-state.rb')
  harness = File.join(root, 'tests/mrbbc/nfcxx/state_entry.rb')
  scenario = File.read(harness)
  expected = inspect_bytes.call(TOPLEVEL_BINDING.eval(File.read(driver_source) + "\n" + scenario))
  %w[8 4 16].each do |value|
    output, error, status = run.call(['--backend=mrbbc', "--mrbbc-value=#{value}", driver_source, harness])
    check.call("real nfcxx-state lowering failed: #{error}", status.success?)
    check.call("real nfcxx-state runtime differs for layout #{value}",
               build_and_run.call(output, value, "state#{value}") == expected)
  end
  %w[array_drop_select exception_hierarchy iter_each_char array_last array_collections append_alias collection_override sup_array_each_block
     symbol_pool symbol_intern_gc predicate_empty predicate_override predicate_symbol_blocks
     visibility_named visibility_reopen visibility_conditional visibility_inline
     str_pred meta_alias tap_simple tap_then iter_each_obj method_loop_return num_pred num_pred_chain bits_int bits_flags
     array_reverse array_reverse_each array_each_with_index hash_key hash_default hash_default_value].each do |fixture|
    path = File.join(root, "tests/mrbbc/lower/#{fixture}.rb")
    # Pinned mruby reads each_char's live String length; CRuby snapshots it during mutation.
    reference = fixture == 'iter_each_char' ? File.binread(path.sub(/\.rb\z/, '.want')) :
      inspect_bytes.call(TOPLEVEL_BINDING.eval(File.read(path)))
    %w[8 4 16].each do |value|
      output, error, status = run.call(['--backend=mrbbc', "--mrbbc-value=#{value}", path])
      check.call("collection lowering failed for #{fixture}: #{error}", status.success?)
      actual = build_and_run.call(output, value, "#{fixture}#{value}")
      check.call("collection runtime differs for #{fixture}, layout #{value}: #{actual.inspect} != #{reference.inspect}",
                 actual == reference)
    end
  end

  frozen_source = File.join(dir, 'frozen.rb')
  %w[8 4 16].each do |value|
    File.write(frozen_source, "# frozen_string_literal: true\ns = 'no thawing'\n[s.frozen?, (s + '!').frozen?]\n")
    output, error, status = run.call(['--backend=mrbbc', "--mrbbc-value=#{value}", frozen_source])
    check.call("FSTRING lowering failed: #{error}", status.success?)
    check.call('FSTRING lost frozen state', build_and_run.call(output, value, "frozen#{value}") == "[true, false]\n")
    File.write(frozen_source, "# frozen_string_literal: true\ns = 'no thawing'\ns << '!'\n")
    output, error, status = run.call(['--backend=mrbbc', "--mrbbc-value=#{value}", frozen_source])
    check.call("FSTRING mutation lowering failed: #{error}", status.success?)
    errors = build_and_run.call(output, value, "frozen_error#{value}", 1)
    check.call('FSTRING mutation did not raise FrozenError', errors.include?("can't modify frozen String (FrozenError)"))
  end
  refused = File.join(dir, 'refused.rb')
  File.write(refused, "`echo no_shell`\n")
  output, error, status = run.call(['--backend=mrbbc', refused])
  check.call('unsupported code did not refuse atomically', status.exitstatus == 3 && output.empty? && error.start_with?('refused:'))

  c_out, error, status = run.call(['--backend=mrbbc', '--mrbbc-value=4', '--mrbbc-pointer=4', '--mrbbc-emit=c', source])
  check.call("C99 emission failed: #{error}", status.success? && c_out.include?('mrb_irep_0(') && c_out.include?('sizeof(void *) == 4'))

  native_src = File.join(dir, 'native_call.rb')
  File.write(native_src, "foo(1)\n")
  output, error, status = run.call(['--backend=mrbbc', '--mrbbc-native=foo', native_src])
  check.call("native-method flag failed: #{error}", status.success? && output.start_with?('(ir-module '))

  bad_args = [[], ['--mrbbc-value=7', source], ['--mrbbc-value=8', '--mrbbc-value=4', source],
              ['--mrbbc-pointer=2', source], ['--mrbbc-pointer=8', '--mrbbc-pointer=4', source],
              ['--mrbbc-emit=asm', source], ['--mrbbc-emit=ir', '--mrbbc-emit=c', source],
              ['--mrbbc-native=', source],
              ['--annotated', source], ['--units', 'plan.json', source]]
  bad_args.each do |args|
    output, error, status = run.call(['--backend=mrbbc', *args])
    check.call("invalid mrbbc arguments accepted: #{args.inspect}", status.exitstatus == 2 && output.empty? && error.start_with?('bc2cpp:'))
  end
  [['--backend=unknown', source], ['--backend'], ['--backend=cpp', '--backend=mrbbc', source],
   ['--mrbbc-value=8', source], ['--mrbbc-pointer=4', source], ['--mrbbc-emit=c', source],
   ['--mrbbc-native=foo', source]].each do |args|
    output, error, status = run.call(args)
    check.call("invalid backend selector accepted: #{args.inspect}", status.exitstatus == 2 && output.empty? && error.start_with?('bc2cpp:'))
  end
  %w[BC2CPP_BUILD_GEMS NATIVE_SRCS FOREIGN_RUBY_SRCS BC2CPP_LINKED_NATIVE_SRCS BC2CPP_LINKED_RUBY_SRCS
     ONLY_OWNERS OTHER_OWNERS BC2CPP_TYPE_FACTS BC2CPP_TYPE_CHECK_ONLY BC2CPP_SELF_REGISTERING].each do |key|
    value = %w[BC2CPP_TYPE_CHECK_ONLY BC2CPP_SELF_REGISTERING].include?(key) ? '1' : 'unhandled'
    output, error, status = run.call(['--backend=mrbbc', source], key => value)
    check.call("C++ build input #{key} was ignored", status.exitstatus == 2 && output.empty? && error.include?(key))
  end
  output, error, status = run.call(['--backend=mrbbc', source], 'BC2CPP_MRBBC_LOWER' => File.join(dir, 'missing-lower'))
  check.call('missing lowerer not diagnosed', status.exitstatus == 1 && output.empty? && error.include?('setup-mrbbc.sh'))
  output, error, status = run.call(['--backend=mrbbc', File.join(dir, 'missing.rb')])
  check.call('missing source not diagnosed', status.exitstatus == 1 && output.empty? && error.include?('missing.rb'))
  syntax = File.join(dir, 'syntax.rb')
  File.write(syntax, "def broken(\n")
  output, error, status = run.call(['--backend=mrbbc', syntax])
  check.call('invalid Ruby leaked output or succeeded', status.exitstatus == 1 && output.empty? && !error.empty?)

  partial = File.join(dir, 'partial lower')
  File.write(partial, "#!/bin/sh\nprintf 'partial IR'\nprintf 'refused: test refusal\\n' >&2\nexit 3\n")
  FileUtils.chmod(0o755, partial)
  output, error, status = run.call(['--backend=mrbbc', source], 'BC2CPP_MRBBC_LOWER' => partial)
  check.call('failed lowerer leaked partial IR or lost its status',
             status.exitstatus == 3 && output.empty? && error == "refused: test refusal\n")
  File.write(partial, "#!/bin/sh\nexit 0\n")
  output, error, status = run.call(['--backend=mrbbc', source], 'BC2CPP_MRBBC_LOWER' => partial)
  check.call('empty successful lowering accepted', status.exitstatus == 1 && output.empty? && error.include?('no IR'))
end
puts "bc2cpp mrbbc backend: #{checks} checks passed"
