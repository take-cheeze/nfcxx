#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/bc2cpp's choice between the self-AOT image and the bytecode runner (BC2CPP_RUNNER, image.rb), against a stub
# image and a stub bytecode setup: no world, mruby or CRuby 4 needed. The real image is checked by the self-aot CI job.

require 'fileutils'
require 'open3'
require 'tmpdir'
require_relative '../../bc2cpp/tools/self_compile/image'

REPO = File.expand_path('../..', __dir__)
$failures = 0

def check(name, ok, detail = nil)
  if ok
    puts "ok   #{name}"
  else
    $failures += 1
    puts "FAIL #{name}#{detail ? ": #{detail}" : ''}"
  end
end

def executable(path, body)
  FileUtils.mkdir_p(File.dirname(path))
  File.write(path, "#!/bin/sh\n#{body}\n")
  File.chmod(0o755, path)
end

Dir.mktmpdir('bc2cpp-route') do |tmp|
  # A copy of the launcher in a stub checkout: its setup-bc2cpp.sh prints a stub bytecode runner, its bc2cpp/ is the real
  # tree (image.rb and the runner's option list).
  root = File.join(tmp, 'checkout')
  FileUtils.mkdir_p(File.join(root, 'scripts'))
  FileUtils.cp(File.join(REPO, 'scripts/bc2cpp-legacy'), File.join(root, 'scripts/bc2cpp-legacy'))
  File.symlink(File.join(REPO, 'bc2cpp'), File.join(root, 'bc2cpp'))
  report = 'echo "$0 $* MRBC=$MRBC BC2CPP_MRUBY=$BC2CPP_MRUBY WORLD=$BC2CPP_WORLD_ROOT"'
  executable(File.join(tmp, 'bytecode/bin/mruby'), report.sub('$0', 'BYTECODE'))
  executable(File.join(root, 'scripts/setup-bc2cpp.sh'), "echo #{File.join(tmp, 'bytecode/bin/mruby')}")

  world = File.join(tmp, 'world')
  other_world = File.join(tmp, 'other-world')
  FileUtils.mkdir_p([world, other_world])
  out = File.join(tmp, 'self')
  source = File.join(tmp, 'tree/tools/bc2cpp/codegen.rb')
  FileUtils.mkdir_p(File.dirname(source))
  mruby = File.join(out, 'runtime/bc2cpp-self/bin/mruby')
  mrbc = File.join(out, 'bootstrap/bc2cpp-runner/bin/mrbc')

  build_image = lambda do
    FileUtils.rm_rf(out)
    File.write(source, "class CodeGen; end\n")
    executable(mruby, report.sub('$0', 'SELF'))
    executable(mrbc, 'exit 0')
    FileUtils.mkdir_p(File.join(out, 'generation'))
    File.write(File.join(out, 'generation/fingerprint'), 'f1')
    File.write(File.join(out, 'generation/host.json'), JSON.generate('fingerprint' => 'f1'))
    Bc2cppSelfImage.write_stamp(out, fingerprint: 'f1', world: world, backend: 'gcc', cxx: 'nfcxx', mruby: mruby,
                                mrbc: mrbc, ruby: 'ruby 4', inputs: Bc2cppSelfImage.input_records([source]))
  end

  base = { 'BC2CPP_SELF_BUILD_DIR' => out, 'BC2CPP_WORLD_ROOT' => world, 'BC2CPP_RPG_DIR' => nil, 'MRBC' => nil,
           'BC2CPP_RUNNER' => nil, 'NFCXX_BACKEND' => nil, 'BC2CPP_RUNNER_CXX' => nil, 'BC2CPP_RUNNER_BUILD_DIR' => nil,
           'BC2CPP_STRICT_KEYS' => nil, 'BC2CPP_ESCAPE_REPORT' => nil }
  run = lambda do |env = {}|
    stdout, stderr, status = Open3.capture3(base.merge(env), File.join(root, 'scripts/bc2cpp-legacy'), '--annotated', 'x.rb')
    [stdout, stderr, status.exitstatus]
  end
  expect = lambda do |name, env, route, stderr_match: nil|
    stdout, stderr, status = run.call(env)
    detail = "status #{status}, stdout #{stdout.inspect}, stderr #{stderr.inspect}"
    if route == :refused
      check(name, status == 2 && stdout.empty? && (stderr_match.nil? || stderr.match?(stderr_match)), detail)
    else
      ok = status.zero? && stdout.start_with?("#{route} --annotated x.rb")
      ok &&= stderr_match ? stderr.match?(stderr_match) : stderr.empty?
      check(name, ok, detail)
    end
    stdout
  end

  # No image: auto is the bytecode runner, silently, as before this route existed.
  expect.call('no image: auto runs the bytecode runner quietly', {}, 'BYTECODE')
  expect.call('no image: self refuses', { 'BC2CPP_RUNNER' => 'self' }, :refused, stderr_match: /image\.json.*setup-bc2cpp-self/)
  expect.call('an unknown BC2CPP_RUNNER refuses', { 'BC2CPP_RUNNER' => 'jit' }, :refused, stderr_match: /auto, bytecode, self/)

  build_image.call
  stdout = expect.call('fresh image: auto runs it', {}, 'SELF')
  check('the self route passes the image mrbc and itself as BC2CPP_MRUBY',
        stdout.include?("MRBC=#{mrbc} ") && stdout.include?("BC2CPP_MRUBY=#{mruby} ") && stdout.include?("WORLD=#{world}"),
        stdout)
  stdout = expect.call('fresh image: a caller MRBC is kept', { 'MRBC' => '/custom/mrbc' }, 'SELF')
  check('the caller MRBC reaches the image', stdout.include?('MRBC=/custom/mrbc '), stdout)
  expect.call('fresh image: self runs it', { 'BC2CPP_RUNNER' => 'self' }, 'SELF')
  stdout = expect.call('fresh image: bytecode runs the bytecode runner', { 'BC2CPP_RUNNER' => 'bytecode' }, 'BYTECODE')
  check('the bytecode route passes its own mrbc', stdout.include?("MRBC=#{File.join(tmp, 'bytecode/bin/mrbc')} "), stdout)
  expect.call('BC2CPP_RPG_DIR selects the world like BC2CPP_WORLD_ROOT',
              { 'BC2CPP_WORLD_ROOT' => nil, 'BC2CPP_RPG_DIR' => world }, 'SELF')
  link = File.join(tmp, 'world-link')
  File.symlink(world, link)
  expect.call('the same world through a symlink', { 'BC2CPP_WORLD_ROOT' => link }, 'SELF')
  expect.call('the image backend is accepted', { 'NFCXX_BACKEND' => 'gcc' }, 'SELF')

  # Settings the image cannot honor: auto keeps the bytecode runner quietly, self says why.
  { 'BC2CPP_STRICT_KEYS' => '0', 'BC2CPP_ESCAPE_REPORT' => '1', 'BC2CPP_RUNNER_CXX' => 'clang++',
    'BC2CPP_RUNNER_BUILD_DIR' => File.join(tmp, 'runner'), 'NFCXX_BACKEND' => 'qbe' }.each do |key, value|
    expect.call("#{key}=#{value}: auto runs the bytecode runner", { key => value }, 'BYTECODE')
    expect.call("#{key}=#{value}: self refuses", { key => value, 'BC2CPP_RUNNER' => 'self' }, :refused,
                stderr_match: /cannot run with #{key}/)
  end

  # The stale rule. A touched input with the same bytes stays fresh (digest fallback).
  File.utime(Time.now + 5, Time.now + 5, source)
  expect.call('an input touched without a content change stays fresh', {}, 'SELF')
  stale = lambda do |name, pattern, &change|
    build_image.call
    change.call
    expect.call("#{name}: auto falls back with a note", {}, 'BYTECODE', stderr_match: /stale \(.*#{pattern}/)
    expect.call("#{name}: self refuses", { 'BC2CPP_RUNNER' => 'self' }, :refused, stderr_match: /not usable: .*#{pattern}/)
  end
  stale.call('a changed input', 'codegen.rb changed') { File.write(source, "class CodeGen; def x; end; end\n") }
  stale.call('a removed input', 'codegen.rb is missing') { File.unlink(source) }
  stale.call('a regenerated fingerprint', 'fingerprint does not match') do
    File.write(File.join(out, 'generation/fingerprint'), 'f2')
  end
  stale.call('a host.json of another generation', 'host.json does not match') do
    File.write(File.join(out, 'generation/host.json'), JSON.generate('fingerprint' => 'f2'))
  end
  stale.call('a missing image executable', 'mruby is missing') { File.unlink(mruby) }
  build_image.call
  expect.call('another world: auto falls back', { 'BC2CPP_WORLD_ROOT' => other_world }, 'BYTECODE',
              stderr_match: /built for the world/)
  stale.call('an unreadable stamp', 'unreadable') { File.write(File.join(out, 'image.json'), '{') }
  stale.call('another stamp format', 'format') do
    stamp = JSON.parse(File.read(File.join(out, 'image.json')))
    File.write(File.join(out, 'image.json'), JSON.generate(stamp.merge('format' => 0)))
  end

  # The baked index maps names to the tree, then the world.
  tree = File.join(tmp, 'tree')
  File.write(File.join(world, 'lint.rb'), '')
  index = File.join(tmp, 'index')
  File.write(index, "tools/bc2cpp/codegen\nlint\n")
  build_image.call
  check('baked names resolve in the tree and the world',
        Bc2cppSelfImage.baked_originals(index, tree: tree, world: world) == [source, File.join(world, 'lint.rb')])
  File.write(index, "tools/bc2cpp/absent\n")
  begin
    Bc2cppSelfImage.baked_originals(index, tree: tree, world: world)
    check('an unresolvable baked name raises', false)
  rescue RuntimeError => e
    check('an unresolvable baked name raises', e.message.include?('tools/bc2cpp/absent'))
  end
end

abort "bc2cpp runner route: #{$failures} failure(s)" unless $failures.zero?
puts 'bc2cpp runner route: PASS'
