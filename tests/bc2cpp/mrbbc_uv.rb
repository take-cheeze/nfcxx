#!/usr/bin/env ruby
# frozen_string_literal: true

# Real host I/O through the optional libuv runtime, compared with Ruby in every value layout under GC stress.
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
onig, onig_status = Open3.capture2(File.join(root, 'tests/mrbbc/runtime/onigmo.sh'))
abort 'onigmo.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")
lower = File.join(root, 'build/mrbbc/mrbbc_lower')
qbe = ENV.fetch('QBE', File.join(root, 'build/qbe/qbe'))
abort 'run scripts/setup-mrbbc.sh and scripts/setup-qbe.sh first' unless [lower, qbe].all? { |p| File.executable?(p) }
uv, error, status = Open3.capture3('pkg-config', '--cflags', '--libs', 'libuv')
abort "libuv development files are required (pkg-config libuv): #{error}" unless status.success?
uv_flags = Shellwords.split(uv)
cc = ENV.fetch('CC', 'cc')
extra = Shellwords.split(ENV.fetch('RT_CFLAGS', ''))
checks = 0
check = lambda do |message, condition|
  raise message unless condition

  checks += 1
end

Dir.mktmpdir('mrbbc-uv') do |dir|
  env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
           .to_h { |key| [key, nil] }
  env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => File.join(dir, 'no-world'), 'OUT_DIR' => dir,
             'OUT_SYMBOL' => 'host', 'BC2CPP_MRBBC_LOWER' => lower)
  build = lambda do |value, name, sources, hosted = true|
    ir, err, result = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                  '--backend=mrbbc', "--mrbbc-value=#{value}", *sources)
    check.call("lower #{name}: #{err}", result.success?)
    ir_path = File.join(dir, "#{name}.ir")
    File.binwrite(ir_path, ir)
    ssa, err, result = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), ir_path)
    check.call("emit #{name}: #{err}", result.success?)
    ssa_path = File.join(dir, "#{name}.ssa")
    File.write(ssa_path, ssa)
    asm, err, result = Open3.capture3(qbe, ssa_path)
    check.call("qbe #{name}: #{err}", result.success?)
    asm_path = File.join(dir, "#{name}.s")
    File.write(asm_path, asm)
    exe = File.join(dir, name)
    rt = File.join(root, 'tests/mrbbc/runtime')
    flags = hosted ? ['-DMRBBC_LIBUV=1', File.join(rt, 'mrbrt_uv.c'), *uv_flags] : []
    _, err, result = Open3.capture3(cc, '-std=c99', '-Wall', '-Wextra', '-Werror', "-DMRBBC_VALUE=#{value}",
                                  '-DMRBBC_GC_THRESHOLD=1', *extra, asm_path, File.join(rt, 'mrbrt.c'),
                                  File.join(rt, 'uv_driver.c'), *flags, "-I#{onig_inc}", onig_lib, '-lm', '-o', exe)
    check.call("link #{name}: #{err}", result.success?)
    exe
  end
  fixture = lambda do |name, source|
    path = File.join(dir, "#{name}.rb")
    File.write(path, source)
    path
  end
  state = File.join(root, 'scripts/nfcxx-state.rb')
  harness = File.join(root, 'tests/mrbbc/nfcxx/state_io_entry.rb')
  byte_mode = '$stdin.binmode; $stdout.binmode; $stderr.binmode; ARGV.map!(&:b)' + "\n"
  reference = fixture.call('reference', byte_mode + "require #{state.dump}\n" + File.read(harness))
  io = fixture.call('streams', <<~'RUBY')
    a = ARGV
    a << "mutated"
    $stdout.write([a == ARGV, ARGV, $stdin.read, $stdin.read, STDIN == $stdin, STDOUT == $stdout, STDERR == $stderr].inspect)
    $stderr.write("stderr\x00ok")
  RUBY
  override = fixture.call('override', <<~'RUBY')
    class Reader
      def read
        "user read"
      end
      def write(data)
        "user " + data
      end
      def path
        "user path"
      end
    end
    $stdout.write([Reader.new.read, Reader.new.write("write"), Reader.new.path].inspect)
  RUBY
  file_paths = fixture.call('file_paths', <<~'RUBY')
    raise 'absolute File constant' unless ::File == File
    reader = nil
    read_ok = File.open(ARGV[0], "rb") do |file|
      reader = file
      file.path == ARGV[0]
    end
    writer = nil
    write_ok = File.open(ARGV[1], "wb") do |file|
      writer = file
      file.write("path bytes")
      file.path == ARGV[1]
    end
    Array.new(32) { |i| i.to_s }
    $stdout.write([read_ok, write_ok, reader.path == ARGV[0], writer.path == ARGV[1], [reader, writer].map(&:path) == ARGV,
                   File.read(ARGV[1]) == "path bytes"].inspect)
  RUBY
  # File.open without a block (rpg-maker-clone's `LCF::MapUnit.new(File.open(path))`): the IO itself, read whole or by length.
  # The program defines an open of its own (as mruby-stringio's StringIO.open), so File.open is looked up first.
  open_io = fixture.call('open_io', <<~'RUBY')
    class Opener
      def open(x)
        x
      end
    end
    raise 'Opener#open' unless Opener.new.open(1) == 1
    io = File.open(ARGV[0])
    rb = File.open(ARGV[0], "rb")
    head = rb.read(4)
    $stdout.write([io.path == ARGV[0], head.bytes, head.encoding.to_s, rb.read(0), rb.read(3).bytes, rb.read(1 << 20).bytesize,
                   rb.read(1), rb.read(0), rb.read, rb.read(nil), io.read.bytesize, io.read, io.read(2)].inspect)
  RUBY
  # IO#close, IO#closed? and IO#rewind of a File.open's IO (with and without a block) and closed? of a standard stream: a
  # second close is nil, rewind reads the content again, and a read or a rewind after close is IOError (the cases below)
  close_io = fixture.call('close_io', <<~'RUBY')
    io = File.open(ARGV[0])
    before = io.closed?
    head = io.read(3)
    first = io.close
    after = io.closed?
    again = io.close
    inside = File.open(ARGV[0]) { |file| [file.closed?, file.close, file.closed?] }
    rw = File.open(ARGV[0], "rb")
    part = rw.read(3)
    rest = rw.read.bytesize
    wound = [rw.rewind, rw.read(4), rw.rewind, rw.read.bytesize]
    lines = File.open(ARGV[0]) { |file| [file.read(2), file.rewind, file.read(3)] }
    $stdout.write([before, head, first, after, again, inside, part, rest, wound, lines, $stdout.closed?, STDERR.closed?].inspect)
  RUBY
  path_mutation = fixture.call('path_mutation', <<~'RUBY')
    original = String.new(ARGV[0])
    path = String.new(original)
    File.open(path, "wb") do |file|
      file.path << ('x' * 2048)
      file.write("bound target")
    end
    $stdout.write(File.read(original))
  RUBY
  # IO#each_line of a File.open's IO (rpg-maker-clone's ini reader): the lines it has not read, then nothing is left
  file_lines = fixture.call('file_lines', <<~'RUBY')
    lines = []
    rest = File.open(ARGV[0], "r") do |file|
      file.each_line { |line| lines << line }
      file.each_line { |line| lines << :again }
      file.read
    end
    chomped = []
    File.open(ARGV[0]) { |file| file.each_line(chomp: true) { |line| chomped << line } }
    title = File.open(ARGV[0]) do |file|
      file.each_line { |line| break line[10..-1] if line.start_with?("GameTitle=") }
    end
    $stdout.write([lines, rest, chomped, title].inspect)
  RUBY
  lines_file = File.join(dir, 'lines.ini')
  File.write(lines_file, "[RPG_RT]\r\nGameTitle=Quest\n\nlast")
  predicates = fixture.call('predicates', <<~'RUBY')
    $stdout.write([File.exist?(ARGV[0]), File.file?(ARGV[0]), File.directory?(ARGV[0]), Dir.exist?(ARGV[0]),
                   File.exist?(ARGV[1]), File.file?(ARGV[1]), File.directory?(ARGV[1]), Dir.exist?(ARGV[1]),
                   File.file?(ARGV[2]), Dir.exist?(ARGV[2]), File.executable?(ARGV[2]), File.read(ARGV[2])].inspect)
  RUBY
  # optcarrot's ROM and battery I/O: File.binread (ASCII-8BIT), File.binwrite, File.readable? and IO.read
  binary = fixture.call('binary', <<~'RUBY')
    rom = File.readable?(ARGV[0]) ? File.binread(ARGV[0]) : nil
    n = File.binwrite(ARGV[1], rom + "sav")
    $stdout.write([rom.encoding.to_s, rom.bytesize, rom.bytes.last, n, File.readable?(ARGV[2]), IO.read(ARGV[1]).bytesize,
                   File.binread(ARGV[1]) == rom + "sav"].inspect)
  RUBY
  rom_file = File.join(dir, 'rom.nes')
  File.binwrite(rom_file, "NES\x1a".b + (0..255).map(&:chr).join.b * 3)
  plain = File.join(dir, 'plain')
  File.write(plain, 'symlink bytes')
  File.chmod(0o600, plain)
  linked = File.join(dir, 'linked')
  File.symlink(plain, linked)
  cases = {
    'missing' => ['File.read(ARGV[0])', 'Errno::ENOENT'],
    'missing_binread' => ['File.binread(ARGV[0])', 'Errno::ENOENT'],
    'nul' => ['File.read("bad\x00path")', 'ArgumentError'],
    'write_type' => ['File.write(ARGV[0], 1)', 'NotImplementedError'],
    'read_stdout' => ['$stdout.read', 'IOError'],
    'write_stdin' => ['$stdin.write("no")', 'IOError'],
    'read_length' => ['$stdin.read(1)', 'NotImplementedError'],
    'host_new' => ['File.new', 'NotImplementedError'],
    'missing_open' => ['File.open(ARGV[0])', 'Errno::ENOENT'],
    'open_write' => ['File.open(ARGV[0], "w")', 'NotImplementedError'],
    'read_negative' => ['File.open(ARGV[0]).read(-1)', 'ArgumentError'],
    'path_receiver' => ['Object.new.path', 'NoMethodError'],
    'close_receiver' => ['Object.new.closed?', 'NoMethodError'],
    'close_stdout' => ['$stdout.close', 'NotImplementedError'],
    'read_closed' => ['io = File.open(ARGV[0]); io.close; io.read', 'IOError'],
    'rewind_closed' => ['io = File.open(ARGV[0]); io.close; io.rewind', 'IOError'],
    'rewind_stdout' => ['$stdout.rewind', 'NotImplementedError']
  }
  %w[8 4 16].each do |value|
    exe = build.call(value, "state#{value}", [state, harness])
    path = File.join(dir, "records#{value}")
    args = [path, dir, "space argument", "日本語", ""]
    ["", ("a\x00\xff\n".b * 20000)].each do |input|
      expected, expected_err, expected_status = Open3.capture3(RbConfig.ruby, reference, *args, stdin_data: input)
      bytes = File.binread(path)
      actual, err, result = Open3.capture3(exe, *args, stdin_data: input)
      check.call("state status layout #{value}", expected_status.success? && result.success?)
      check.call("state stdout layout #{value}", actual.b == expected.b)
      check.call("state stderr layout #{value}", err == expected_err)
      check.call("state file layout #{value}", File.binread(path) == bytes)
    end
    [[io, "streams#{value}", ["one", "two"]], [override, "override#{value}", []],
     [predicates, "predicates#{value}", [dir, File.join(dir, 'absent'), linked]],
     [binary, "binary#{value}", [rom_file, File.join(dir, "rom#{value}.sav"), File.join(dir, 'absent')]],
     [file_paths, "file_paths#{value}", [rom_file, File.join(dir, "日本語 path#{value}.dat")]],
     [open_io, "open_io#{value}", [rom_file]], [close_io, "close_io#{value}", [rom_file]],
     [path_mutation, "path_mutation#{value}", [File.join(dir, "mutable#{value}.dat")]],
     [file_lines, "file_lines#{value}", [lines_file]]].each do |src, name, args2|
      exe = build.call(value, name, [src])
      ref = fixture.call("reference_#{name}", byte_mode + File.read(src))
      expected, expected_err, expected_status = Open3.capture3(RbConfig.ruby, ref, *args2, stdin_data: "input\x00bytes")
      actual, err, result = Open3.capture3(exe, *args2, stdin_data: "input\x00bytes")
      check.call("#{name} differs: #{[actual, err, result.exitstatus].inspect} != #{[expected, expected_err, expected_status.exitstatus].inspect}",
                 expected_status.success? && result.success? && actual == expected && err == expected_err)
    end
    cases.each do |name, (source, error_class)|
      src = fixture.call(name, source)
      exe = build.call(value, "#{name}#{value}", [src])
      target = File.join(dir, name.start_with?('missing') ? 'nonexistent' : 'sentinel')
      File.write(target, 'preserved') unless name.start_with?('missing')
      out, err, result = Open3.capture3(exe, target)
      check.call("#{name} error layout #{value}: #{err}", result.exitstatus == 1 && out.empty? && err.end_with?("(#{error_class})\n"))
      check.call('invalid write truncated its target', File.read(target) == 'preserved') if name == 'write_type'
    end
    # without libuv the standard streams' output goes through stdio, as Kernel#puts does; their input and files need the host
    src = fixture.call('unhosted', '$stdout.write("ok")' + "\n" + '$stdin.read')
    exe = build.call(value, "unhosted#{value}", [src], false)
    out, err, result = Open3.capture3(exe)
    check.call('unhosted I/O was not refused', result.exitstatus == 1 && out == 'ok' && err.include?('MRBBC_LIBUV=1'))
  end
end
puts "bc2cpp mrbbc libuv runtime: #{checks} checks passed"
