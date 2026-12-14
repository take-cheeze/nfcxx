#!/usr/bin/env ruby
# Real compiler/runner checks for binary stdin, nonzero statuses, parity failures and lowering refusals.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require 'json'

root = File.expand_path('../..', __dir__)
runner = File.join(root, 'bc2cpp/tools/script_world/compiled_run.rb')
ruby = RbConfig.ruby
checks = 0
check = lambda do |message, condition|
  raise message unless condition
  checks += 1
end
Dir.mktmpdir('mrbbc-world-runner') do |dir|
  source = File.join(dir, 'echo.rb')
  File.write(source, <<~'RUBY')
    def main(args)
      $stdout.write($stdin.read)
      $stderr.write(args[0])
      args[0] == 'bad' ? 2 : 0
    end
    exit main(ARGV)
  RUBY
  File.binwrite(File.join(dir, 'input'), "stdin\0\xff\n".b)
  cases = File.join(dir, 'cases')
  File.write(cases, "<input good\n<input bad\n")
  args = [ruby, runner, '--script', source, '--tail', 'exit main(ARGV)\n',
          '--entry', 'main(ARGV)', '--cases', cases, '--chdir', dir]
  out, err, status = Open3.capture3(*args)
  check.call("binary stdin/status parity: #{out}#{err}", status.success? && out.include?('cases: 2/2'))
  encoded = File.join(dir, 'binary-cases')
  File.write(encoded, ["<literal-argument", "\xff\n".b].map { |arg| JSON.generate([[arg].pack('m0')]) }.join("\n"))
  binary_args = args.dup
  binary_args[binary_args.index('--cases') + 1] = encoded
  out, err, status = Open3.capture3(*binary_args, '--cases-format', 'base64-json')
  check.call("binary argv parity: #{out}#{err}", status.success? && out.include?('cases: 2/2'))
  wrong = File.join(dir, 'wrong.rb')
  File.write(wrong, 'exit 7')
  out, err, status = Open3.capture3(*args, '--reference-script', wrong)
  check.call("mismatch must fail: #{out}#{err}", !status.success? && out.include?('cases: 0/2'))
  # an opcode the lowering does not take (UNDEF in a class body). A self call of an undefined name no longer stands for an
  # unsupported world: it is a NoMethodError at run time, as CRuby's.
  File.write(source, "class C\n  def f = 0\n  undef f\nend\ndef main(args) = 0\nexit main(ARGV)\n")
  out, err, status = Open3.capture3(*args)
  check.call("unsupported world must fail lowering: #{out}#{err}", !status.success? && err.include?('refused:'))
  File.write(cases, "# no cases\n")
  _, err, status = Open3.capture3(*args)
  check.call('an empty corpus must fail', !status.success? && err.include?('world has no cases'))
  world = "mrbbc_skip_fixture_#{Process.pid}"
  fixture = File.join(root, "tests/bc2cpp/run_#{world}.sh")
  begin
    File.write(fixture, "#!/bin/sh\necho 'SKIP missing tool'\nexit 0\n")
    File.chmod(0o755, fixture)
    list = File.join(dir, 'worlds.list')
    File.write(list, "#{world} 1\n")
    out, err, status = Open3.capture3(ruby, File.join(root, 'tests/bc2cpp/run_worlds.rb'),
                                    '--list', list)
    check.call("a skipped native world must fail: #{out}#{err}", !status.success? && out.include?('0/1 passed'))
  ensure
    FileUtils.rm_f(fixture)
  end
end
puts "mrbbc world runner: #{checks} checks passed"
