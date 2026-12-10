# frozen_string_literal: true

require 'open3'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
bc2cpp = File.join(root, 'scripts/bc2cpp')

Dir.mktmpdir('slot-bytecode') do |dir|
  {
    'luac' => 'lua54_lower', 'cnut' => 'sq_lower', 'mpy' => 'mpy_lower',
    'qjsbc' => 'qjs_lower', 'yarb' => 'yarvbc_lower'
  }.each do |extension, executable|
    input = File.join(dir, "invalid input.#{extension}")
    File.binwrite(input, 'invalid bytecode')
    direct = File.join(root, 'build/slot-bytecode', executable)
    expected_out, expected_err, expected_status = Open3.capture3(direct, input)
    out, err, status = Open3.capture3(bc2cpp, input)
    unless !expected_status.success? && expected_out.empty? && !expected_err.empty? &&
           out.empty? && err == expected_err && status.exitstatus == expected_status.exitstatus
      abort "#{extension} refusal differs from direct lowering: #{err}"
    end
  end

  if RUBY_VERSION.start_with?('3.3.')
    input = File.join(dir, 'program.bytecode')
    File.binwrite(input, RubyVM::InstructionSequence.compile('x = 20; x + 22').to_binary)
    out, err, status = Open3.capture3(bc2cpp, '--input=yarv', input)
    abort "YARV bytecode failed to lower: #{err}" unless status.success? && out.start_with?('(ir-module ')
  end

  input = File.join(dir, 'invalid input.luac')
  [['--backend=cpp', input], ['--mrbbc-value=8', input], ['--emit=c', input], [input, input]].each do |args|
    out, err, status = Open3.capture3(bc2cpp, *args)
    unless out.empty? && err.start_with?('bc2cpp:') && status.exitstatus == 2
      abort "unexpected result for #{args.inspect}: #{err}"
    end
  end
end

puts 'bc2cpp slot bytecode dispatch: PASS'
