#!/usr/bin/env ruby
# frozen_string_literal: true

# Real host I/O through the optional libuv runtime, compared with Ruby in every value layout under GC stress.
# MRBBC_UV_VALUES picks the layouts (default "8 4 16").
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require 'fileutils'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'
require_relative '../../bc2cpp/tools/script_world/reference_ruby'

root = File.expand_path('../..', __dir__)
onig, onig_status = Open3.capture2(File.join(root, 'tests/mrbbc/runtime/naraku.sh'))
abort 'naraku.sh failed' unless onig_status.success?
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
  # the lowering and the emitter start without re-resolving the Gemfile (reference_ruby.rb: the same gems load)
  ruby_env, ruby = ScriptWorldReferenceRuby.command
  build = lambda do |value, name, sources, hosted = true, natives: []|
    lower_env = natives.empty? ? env : env.merge('BC2CPP_MRBBC_NATIVE' => natives.join(','))
    ir, err, result = Open3.capture3(ruby_env.merge(lower_env), *ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                  "--mrbbc-value=#{value}", *sources)
    check.call("lower #{name}: #{err}", result.success?)
    ir_path = File.join(dir, "#{name}.ir")
    File.binwrite(ir_path, ir)
    ssa, err, result = Open3.capture3(ruby_env, *ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), ir_path)
    check.call("emit #{name}: #{err}", result.success?)
    ssa_path = File.join(dir, "#{name}.ssa")
    File.write(ssa_path, ssa)
    asm, err, result = Open3.capture3(qbe, ssa_path)
    check.call("qbe #{name}: #{err}", result.success?)
    asm_path = File.join(dir, "#{name}.s")
    File.write(asm_path, asm)
    exe = File.join(dir, name)
    rt = File.join(root, 'tests/mrbbc/runtime')
    cflags = ['-std=c99', '-Wall', '-Wextra', '-Werror', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_THRESHOLD=1', *extra,
              *(hosted ? ['-DMRBBC_LIBUV=1', *uv_flags.grep(/\A-I/)] : []), "-I#{onig_inc}"]
    # The runtime's objects come from the cache (mrbbc_runtime_cache.rb): one compile per flag set, not one per program.
    objects = begin
      (hosted ? %w[mrbrt.c mrbrt_uv.c] : %w[mrbrt.c]).map { |source| MrbbcRuntimeCache.object(cc, source, cflags) }
    rescue MrbbcRuntimeCache::Error => e
      check.call("runtime #{name}: #{e.message}", false)
    end
    _, err, result = Open3.capture3(cc, *cflags, asm_path, *objects, File.join(rt, 'uv_driver.c'),
                                  *(hosted ? uv_flags : []), onig_lib, '-lm', '-o', exe)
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
  # The byte reads and the position of a File.open's IO (rpg-maker-clone's LCF reader: getbyte, seek, pos, eof? and size of
  # a database it does not map), where the program also has a native gem with those names (StringIO's): the runtime's
  # File answers them (mrbrt.c's FILE_READ_IO)
  byte_io = fixture.call('byte_io', <<~'RUBY')
    io = File.open(ARGV[0], "rb")
    out = [io.getbyte, io.pos, io.read(2).bytes, io.pos, io.eof?, io.size, File.size(ARGV[0])]
    io.seek(1)
    out << io.getbyte << io.pos
    io.seek(io.size)
    out << io.eof? << io.getbyte << io.pos
    out << io.getc
    io.seek(1)
    out << io.getc.bytes << io.pos
    out << (begin; io.readbyte; rescue EOFError => e; e.class; end)
    io.seek(0)
    out << io.readbyte << io.tell
    buf = "old content".dup
    out << io.read(3, buf).equal?(buf) << buf.bytes << io.pos
    io.seek(io.size)
    out << io.read(2, buf) << buf
    lines = []
    File.open(ARGV[1], "r") { |f| f.each_line { |line| lines << line } }
    out << lines
    File.open(ARGV[1], "r") { |f| out << [f.getc, f.getc, f.getc, f.pos] }
    $stdout.write(out.inspect)
  RUBY
  # A file read byte by byte and seeked (FILE_SKIP): each read moves a position, so 4 MiB take a moment, not a copy of
  # the rest per byte (run under a timeout)
  byte_io_scan = fixture.call('byte_io_scan', <<~'RUBY')
    io = File.open(ARGV[0], "rb")
    n = 0
    sum = 0
    while (b = io.getbyte)
      n += 1
      sum += b
    end
    io.seek(io.size / 2)
    half = 0
    half += 1 while io.getbyte
    io.seek(io.size - 3)
    $stdout.write([n, sum, half, io.pos, io.read(2).bytes, io.readbyte, io.eof?].inspect)
  RUBY
  # The same reads in a program with no native gem that has its own methods of those names (pathb-cil-emit's read, an
  # alias each_line): the call dispatches, and a File's misses every program branch, so the runtime's File answers it
  own_read = fixture.call('own_read', <<~'RUBY')
    class Chunk
      def initialize(s) = @s = s
      def read = @s
      def getbyte = 7
      def each = yield(@s)
      alias each_line each
    end
    out = [Chunk.new("own").read, Chunk.new("x").getbyte]
    Chunk.new("one").each_line { |l| out << l }
    out << File.open(ARGV[0], "rb") { |f| f.read }.bytesize
    out << File.open(ARGV[0], "rb") { |f| [f.getbyte, f.getbyte] }
    lines = []
    File.open(ARGV[1], "r") { |f| f.each_line { |line| lines << line } }
    out << lines
    $stdout.write(out.inspect)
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
  # Child processes (mrbbc_process_send on libuv's uv_spawn): backticks, system and spawn (a command line through /bin/sh -c
  # when it has the shell's metacharacters, else exec'd; argv; an environment Hash; exception:), Process.wait/wait2/pid and
  # $? as a Process::Status, Open3.capture2/capture2e/capture3 (stdin_data:, chdir:), and a missing command. Pids vary
  # between runs: only their class, and the status texts with the pid masked.
  children = fixture.call('children', <<~'RUBY')
    r = []
    r << `echo hi`
    r << [$?.success?, $?.exitstatus, $?.exited?, $?.signaled?, $?.termsig, $?.to_i, $?.class, $?.pid.is_a?(Integer), $? == 0]
    r << [system("true"), system("false"), $?.exitstatus, system("sh -c 'exit 3'"), $?.exitstatus, $?.to_i, $?.success?]
    r << [system("nosuchcmd"), $?.exitstatus, system("echo", "a b"), system("exit 5"), $?.exitstatus]
    r << (begin; `nosuchcmd`; rescue => e; [e.class, e.message]; end)
    r << [`printf 'x\ny'`, `exit 3`, $?.exitstatus, $?.to_s.sub(/\d+/, "N"), $?.inspect.sub(/\d+/, "N")]
    r << [system("kill -9 $$"), $?.signaled?, $?.termsig, $?.exitstatus, $?.success?, $?.to_s.sub(/\d+/, "N"), $?.to_i, $?.exited?]
    pid = spawn("sh", "-c", "exit 4")
    r << [Process.wait(pid) == pid, $?.exitstatus, $?.pid == pid]
    r << Process.wait2(spawn("false")).last.exitstatus
    r << (begin; Process.wait; rescue => e; [e.class, e.message]; end)
    r << [Process.pid.is_a?(Integer), Process.last_status.exitstatus, $?.is_a?(Process::Status)]
    require "open3"
    o, s = Open3.capture2("echo hi")
    r << [o, s.success?]
    r << Open3.capture3("sh", "-c", "echo out; echo err >&2; exit 2").then { |a, b, c| [a, b, c.exitstatus] }
    r << Open3.capture2e("sh -c 'echo a; echo b >&2'")[0]
    r << Open3.capture2("cat", stdin_data: "xyz")[0]
    r << Open3.capture3({"FOO" => "bar"}, "sh -c 'echo $FOO'")[0]
    r << Open3.capture2("pwd", chdir: "/")[0]
    r << (begin; Open3.capture3("nosuchcmd"); rescue => e; [e.class, e.message]; end)
    r << (system("false", exception: true) rescue [$!.class, $!.message])
    r << (system("nosuch", exception: true) rescue [$!.class, $!.message])
    r << [system({"X" => "1"}, "sh", "-c", "exit $X"), $?.exitstatus]
    r << [`echo 1;  echo 2`, system(""), $?.exitstatus]
    args = ["-c", "exit 6"]
    r << [system("sh", *args), $?.exitstatus]
    cmd = ["sh", "-c", "echo $A; exit 2"]
    opts = {chdir: "/"}
    o, e, s = Open3.capture3({"A" => "z"}, *cmd, **opts)
    r << [o, e, s.exitstatus, Process.wait(Process.spawn(*["sh", "-c", "exit 7"])).is_a?(Integer), $?.exitstatus]
    # out: / err: to the process's own stdout or stderr
    r << [system("echo to-err", out: $stderr), system("sh -c 'echo e1 >&2'", err: :out), system("sh -c 'echo e2 >&2'", err: 1),
          Process.wait2(spawn({"CXX" => "c"}, "sh", "-c", "echo $CXX", err: $stderr, out: STDERR)).last.exitstatus,
          system("sh -c 'echo o; echo e >&2'", out: :err, err: :out)]
    $stdout.write(r.inspect)
  RUBY
  # fork, Process.fork and IO.pipe (mrbbc_process_fork, mrbbc_io_pipe): a child's work sent back through a pipe, how a child
  # ends (its block's end, exit, exit!, an error, which no rescue or ensure of the parent sees, a signal), its at_exit blocks,
  # a fork without a block, a wait for any of forked and spawned children, and a pipe whose reader is gone
  processes = fixture.call('processes', <<~'RUBY')
    $stdout.sync = true
    r = []
    kids = (1..4).map do |i|
      reader, writer = IO.pipe
      pid = fork do
        reader.close
        writer.binmode
        writer.write(Marshal.dump([i, (1..i * 20_000).to_a, "part #{i}", {sum: i * 0.5}]))
        writer.close
        exit!(0)
      end
      writer.close
      [reader, pid]
    end
    r << kids.map { |reader, pid|
      data = reader.binmode.read
      reader.close
      Process.wait(pid)
      i, list, text, h = Marshal.load(data)
      [i, list.size, list.sum, text, h[:sum], $?.success?, reader.closed?, data.encoding.to_s]
    }
    status = ->(pid) { Process.wait2(pid)[1].exitstatus }
    x = 1
    r << [status.(fork { x = 2 }), x, status.(fork { exit 3 }), status.(fork { exit!(4) }), status.(fork { exit! }), status.(Process.fork { exit(false) })]
    begin
      r << status.(fork { $stderr.reopen("/dev/null", "w"); raise ArgumentError, "in the child" })
      r << status.(fork { begin; raise "a"; rescue => e; exit!(e.message == "a" ? 7 : 8); end })
    rescue => e
      r << [:parent_rescue, e.message]
    ensure
      $stdout.write("ensure once\n")
    end
    pid = fork
    exit!(9) if pid.nil?
    r << [pid.is_a?(Integer), status.(pid)]
    pid = Process.fork
    exit!(5) unless pid
    r << status.(pid)
    pid = fork { system("kill -9 #{Process.pid}") }
    Process.wait(pid)
    r << [$?.signaled?, $?.termsig]
    r << status.(fork { exit!(status.(fork { exit!(6) }) + 1) })
    r << status.(fork { exit!(system("sh -c 'exit 5'") ? 0 : $?.exitstatus) })
    some = [fork { exit!(11) }, spawn("sh", "-c", "exit 12"), fork { exit!(13) }]
    r << some.map { Process.wait2(-1) }.map { |q, st| [some.include?(q), st.exitstatus] }.sort_by(&:last)
    r << (begin; Process.wait; rescue => e; e.class; end)
    pid = fork { sleep 0.05 }
    r << [Process.wait(pid, 1), Process.wait(pid) == pid]
    r << (begin; Process.wait(pid); rescue => e; e.class; end)
    r << Process.respond_to?(:fork)
    def twice(&work) = 2.times.map { fork(&work) }.map { |q| Process.wait2(q)[1].exitstatus }
    r << twice { exit!(21) }

    a, b = IO.pipe
    r << [a.class, b.class, a.fileno.is_a?(Integer), b.write("one\n", "two"), b.print("3"), b.puts("4", [5]), b.close, a.read(3), a.read, a.read, a.read(1), a.close]
    r << (begin; a.read; rescue IOError => e; e.message; end)
    a, b = IO.pipe
    r << (begin; a.write("x"); rescue IOError => e; e.message; end) << (begin; b.read; rescue IOError => e; e.message; end)
    a.close
    r << (begin; b.write("x"); rescue => e; e.class; end)
    b.close
    kept = nil
    r << IO.pipe { |q, w| kept = [q, w]; w << "block"; w.close; q.read } << kept.map { |io| io.closed? }
    r << (begin; IO.pipe { |q, w| kept = [q, w]; raise "out" }; rescue => e; e.message; end) << kept.map { |io| io.closed? }
    # a branch or a rescue in an argument: the receiver is the constant still
    one = r.size > 3 && 1
    r << Marshal.load(Marshal.dump([one && one + 1, one ? :yes : :no, one || 5, (raise "a" rescue 7), (begin; Integer("x"); rescue; 8; end)]))
    # ... and not where a branch chose the receiver
    other = Object.new
    def other.dump(v) = [:other, v]
    r << (one ? other : Marshal).dump(one && 4) << (one.nil? ? Marshal : other).dump(one ? 3 : 2)
    def leave(kept) = IO.pipe { |q, w| kept.replace([q, w]); return :left }
    r << leave(kept) << kept.map { |io| io.closed? } << IO.pipe { |q, w| kept = [q, w]; break :broken } << kept.map { |io| io.closed? }
    # a program the parent starts has no end of the pipe, so the reader sees its end while that program runs
    a, b = IO.pipe
    pid = spawn("sleep", "0.3")
    b.close
    r << [a.read, Process.wait(pid, 1)]
    Process.wait(pid)
    # one value at a time through a pipe
    a, b = IO.pipe
    pid = fork { a.close; 3.times { |i| Marshal.dump({i => "v#{i}"}, b) }; exit!(0) }
    b.close
    r << 3.times.map { Marshal.load(a).to_a } << (begin; Marshal.load(a); rescue EOFError => e; e.message; end)
    Process.wait(pid)
    at_exit { $stdout.write("at_exit #{x}\n") }
    r << status.(fork { x = 5 }) << status.(fork { x = 6; exit!(0) })
    $stdout.write(r.inspect + "\n")
  RUBY
  # Marshal.dump and Marshal.load of plain data: CRuby's bytes (as hex), and its values back, an object used twice being one
  marshal = fixture.call('marshal', <<~'RUBY')
    out = []
    hex = ->(v) { Marshal.dump(v).unpack1("H*") }
    s = "ab"
    a = [1]
    e = "\u00e9"
    big = 2**100
    h = Hash.new(5)
    h[:k] = 1
    values = [nil, true, false, :a, :"\u00e9", "", s, e, "\xff\x00".b, "a".encode("US-ASCII"), [], {}, [s, s, a, a], [1.5, 1.5, s, s],
              [e, "b".b, s, :a, :b, :a, :E], [:"\u00e9", :"\u00e9", :E, "q"], [1e200, 1e200, s, s], [2**40, 2**40, s, s], [big, big, -big, s, s],
              [big, -(2**64), 2**64 - 1, 2**63, 2**63 - 1, -(2**63), 2**48, 2**47, 2**32, 2**31],
              [-(2**30), 2**30, -(2**30) - 1, 2**30 - 1],
              [0, 1, -1, 122, 123, 255, 256, -123, -124, -256, -257, 65535, 65536, -65536, -65537, 2**24, -(2**24), -(2**24) - 1],
              [1e100, 1e15, 1e16, 123456789012345680.0, 0.0001, 0.00012, 0.00001, 0.0, -0.0, 1.0, 100.0, 123.0, 120.0, 0.1, -2.5,
               Float::INFINITY, -Float::INFINITY, 5e-324, 1.7976931348623157e308, 1.0 / 3, 2.0**-256, 2.0**-255, 2.0**256],
              {"k" => [1, {x: nil}], 2 => 3.5, nil => :a, [1] => {}}, h, (0...300).map { |i| "s#{i}" * 3 } * 2, "x" * 70_000]
    values.each do |v|
      out << hex.(v)
      back = Marshal.load(Marshal.dump(v))
      out << (back == v) << back.class << (hex.(back) == hex.(v))
    end
    out << hex.([0.0 / 0.0]) << Marshal.load(Marshal.dump(0.0 / 0.0)).nan?
    back = Marshal.load(Marshal.dump([s, s, a, a]))
    out << back[0].equal?(back[1]) << back[2].equal?(back[3]) << back[0].equal?(s) << back[0].frozen?
    out << (back[0] << "c") << back[1] << s
    out << Marshal.load(Marshal.dump(h))[:none] << Marshal.load(Marshal.dump(-0.0)).to_s
    out << [e, "b".b, "a".encode("US-ASCII"), :a].map { |v| Marshal.load(Marshal.dump(v)).encoding.to_s } << Marshal.dump(1).encoding.to_s
    out << Marshal.load(Marshal.dump(:"\u00e9")).to_s.bytes << Marshal.load(Marshal.dump(["abc".to_sym]))[0].equal?(:abc)
    loop_ = [1]
    loop_ << loop_ << {loop_: loop_}
    out << hex.(loop_)
    back = Marshal.load(Marshal.dump(loop_))
    out << back[1].equal?(back) << back[2][:loop_].equal?(back)
    deep = []
    2000.times { deep = [deep] }
    out << hex.(deep).size << hex.(Marshal.load(Marshal.dump(deep))).size
    many = (0...20_000).map { |i| [i, "s#{i}", :"y#{i % 7}", i * 0.25] }
    out << (Marshal.load(Marshal.dump(many)) == many)
    k = Marshal.load(Marshal.dump({"key" => 1})).keys[0]
    out << k.frozen? << k
    # refused, or damaged
    try = ->(&b) { begin; b.call; rescue => err; [err.class, err.message]; end }
    out << try.() { Marshal.dump(proc {}) } << try.() { Marshal.dump([Hash.new { 1 }]) } << try.() { Marshal.load(5) }
    out << try.() { Marshal.dump($stdout) }
    ["", "\x04", "\x04\x08", "\x04\x08[", "\x04\x08[\x07i\x06", "\x03\x00i\x00", "\x04\x09i\x00", "\x04\x08?", "\x04\x08@\x06",
     "\x04\x08;\x06", "\x04\x08\"\x0aab", "\x04\x08[\x03\xff\xff\xff", "\x04\x08{\x06i\x06"].each { |d| out << try.() { Marshal.load(d) } }
    $stdout.write(out.map(&:inspect).join("\n"))
  RUBY
  # a closed program makes no object from a class name in the data, and does not write one either; nor does it follow data
  # nested without an end
  marshal_errors = {
    'object' => ['class Pt; def initialize; @x = 1; end; end; Marshal.dump(Pt.new)', 'NotImplementedError'],
    'struct' => ['Pt = Struct.new(:x); Marshal.dump([Pt.new(1)])', 'NotImplementedError'],
    'sub_ary' => ['class Li < Array; end; Marshal.dump(Li.new)', 'NotImplementedError'],
    'load_object' => ['class Pt; attr_reader :x; end; Marshal.load("\x04\x08o:\x07Pt\x06:\x07@xi\x06")', 'NotImplementedError'],
    'load_class' => ['Marshal.load("\x04\x08c\x0bString")', 'NotImplementedError'],
    'load_ivar' => ['Marshal.load("\x04\x08I\"\x06a\x06:\x07@xi\x06")', 'NotImplementedError'],
    'load_nested' => ['Marshal.load("\x04\x08" + "[\x06" * 200_000)', 'ArgumentError'],
    'load_nested_ivar' => ['Marshal.load("\x04\x08" + "I:\x06a\x06" * 200_000)', 'ArgumentError'],
    'load_symbol_loop' => ['Marshal.load("\x04\x08I:\x06a\x06;\x00T")', 'NotImplementedError'],
    'load_huge' => ['Marshal.load("\x04\x08\"\x04\xff\xff\xff\x7f")', 'ArgumentError'],
    'load_huge_big' => ['Marshal.load("\x04\x08l+\x04\xff\xff\xff\x7f")', 'ArgumentError'],
    'dump_nested' => ['a = []; 20_000.times { a = [a] }; Marshal.dump(a)', 'ArgumentError'],
    'popen' => ['IO.popen("true")', 'NotImplementedError']
  }
  # what the driver's compiled helpers use (scripts/nfcxx-mrbbc.rb): out: and err: to a file (a path, [path, mode]),
  # err: [:child, :out], File::NULL, a redirection that cannot be opened (its Errno), Dir.mktmpdir(prefix), File.symlink and
  # its Errno, and exec, which replaces the process without running the at_exit blocks. ARGV[0] is an empty directory, which
  # the program leaves empty.
  driver_host = fixture.call('driver_host', <<~'RUBY')
    require "open3"
    require "tmpdir"
    require "fileutils"
    d = ARGV[0]
    o = File.join(d, "o.txt")
    r = []
    r << [system("echo one", out: o), system("echo two", out: [o, "a"]), File.read(o), system("echo three", out: [o, "w"]), File.read(o)]
    e = File.join(d, "e.txt")
    r << [system("sh", "-c", "echo e >&2", err: e), File.read(e), system("sh", "-c", "echo x; echo y >&2", out: e, err: [:child, :out]), File.read(e)]
    r << [system("echo gone", out: File::NULL), File::NULL, Open3.capture2("sh", "-c", "echo k; echo j >&2", err: File::NULL)[0]]
    r << (begin; system("true", out: File.join(d, "no", "x")); rescue SystemCallError => x; [x.class, x.message.sub(d, "D")]; end)
    t = Dir.mktmpdir("mrbbc-t")
    r << [File.directory?(t), File.basename(t).start_with?("mrbbc-t"), Dir.children(t), File.stat(t).mode & 0o777]
    FileUtils.rm_rf(t)
    l = File.join(d, "l.txt")
    r << [File.symlink("o.txt", l), File.symlink?(l), File.read(l)]
    r << (begin; File.symlink("o.txt", l); rescue SystemCallError => x; [x.class, x.message.gsub(d, "D")]; end)
    [o, e, l].each { |f| File.delete(f) }
    at_exit { $stdout.write(" (not run: exec)") }
    $stdout.write(r.inspect)
    $stdout.flush   # (CRuby's exec drops what $stdout still buffers; the runtime's flushes it: the runner flushes first too)
    exec({"X" => "env"}, "sh", "-c", "printf ' exec %s' \"$X\"")
  RUBY
  # at_exit blocks: run last first, after the program's end and after exit, with the output they make
  at_exit_order = fixture.call('at_exit_order', <<~'RUBY')
    at_exit { $stdout.write(" first") }
    at_exit { $stdout.write(" second"); at_exit { $stdout.write(" nested") } }
    $stdout.write("main")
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
  big_file = File.join(dir, 'big.bin')
  File.binwrite(big_file, (0..255).map(&:chr).join.b * 16_384)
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
    'open_mode' => ['File.open(ARGV[0], "q")', 'ArgumentError'],
    'read_negative' => ['File.open(ARGV[0]).read(-1)', 'ArgumentError'],
    'path_receiver' => ['Object.new.path', 'NoMethodError'],
    'close_receiver' => ['Object.new.closed?', 'NoMethodError'],
    'close_stdout' => ['$stdout.close', 'NotImplementedError'],
    'read_closed' => ['io = File.open(ARGV[0]); io.close; io.read', 'IOError'],
    'rewind_closed' => ['io = File.open(ARGV[0]); io.close; io.rewind', 'IOError'],
    'rewind_stdout' => ['$stdout.rewind', 'NotImplementedError'],
    'spawn_missing' => ['spawn("mrbbc-no-such-command")', 'Errno::ENOENT'],
    'backtick_missing' => ['`mrbbc-no-such-command`', 'Errno::ENOENT'],
    'wait_none' => ['Process.wait', 'Errno::ECHILD'],
    'system_type' => ['system("echo", 1)', 'TypeError'],
    'system_option' => ['system("true", in: "/dev/null")', 'NotImplementedError'],
    'status_other' => ['Object.new.exitstatus', 'NoMethodError']
  }.merge(marshal_errors)
  # File, Dir and FileUtils class methods (mrbbc_host_const_send) and a File open on its descriptor (a writing mode, open(2)
  # flags, permission bits: write, puts, read, flock, fsync, fileno, chmod, closed when its block returns, breaks or raises),
  # each run in a working directory of its own (the program removes what it makes: the directory must be empty after)
  host_fs = fixture.call('host_fs', <<~'RUBY')
    require "fileutils"
    r = []
    r << [File.dirname("/"), File.dirname("a/"), File.dirname("//a"), File.dirname("a//b//"), File.dirname("/a"), File.dirname(""), File.dirname("a"), File.dirname("/a/b/c", 2), File.dirname("/a/b/c", 0), File.dirname("a/b", 5), File.dirname("///")]
    r << [File.basename("/", ".rb"), File.basename("a/b.rb", ".rb"), File.basename("a/b.rb", ".*"), File.basename(".rb", ".rb"), File.basename("b.rb/", ".rb"), File.basename("a.tar.gz", ".gz"), File.basename("a.tar.gz", "*"), File.basename("x", ""), File.basename("", ".rb"), File.basename(".bashrc", ".*"), File.basename("a.", ".*"), File.basename("//", "")]
    r << [File.join, File.join("a"), File.join("a/", "/b"), File.join("a//", "b"), File.join("a", "//b"), File.join("", "b"), File.join("a", ""), File.join("a", ["b", ["c"]]), File.join("/", "x"), File.join("", ""), File.join([])]
    r << [File.expand_path("/a/../b/./c/"), File.expand_path("x", "/y"), File.expand_path("../x", "/y/z"), File.expand_path("//a"), File.expand_path("/.."), File.expand_path("a//b", "/"), File.expand_path("/a/b/.."), File.expand_path("", "/q"), File.expand_path("..", "/")]
    r << [File.absolute_path("~", "/r"), File.absolute_path("x/..", "/r"), File.absolute_path?("/x"), File.absolute_path?("x"), File.split("/a/b"), File.split("a"), File.split("/")]
    cwd = Dir.pwd
    r << [File.expand_path("x") == File.join(cwd, "x"), Dir.getwd == cwd, FileUtils.pwd == cwd]
    File.write("f.txt", "one\ntwo\nthree")
    r << [File.size("f.txt"), File.size?("f.txt"), File.size?("nope"), File.zero?("f.txt"), File.empty?("nope"), File.readlines("f.txt")]
    r << [FileUtils.mkdir_p("d/e/f"), FileUtils.mkdir_p(["d/e", "g"]), Dir.exist?("d/e/f"), Dir.children("d").sort, Dir.entries("d/e").sort, Dir.empty?("d/e/f"), Dir.empty?("d"), Dir.empty?("f.txt")]
    r << [FileUtils.touch("d/e/f/t.rb"), FileUtils.touch(["d/x.rb", "d/.hidden.rb"]), File.rename("f.txt", "d/f.txt"), FileUtils.cp("d/f.txt", "g"), FileUtils.mv("g/f.txt", "g/h.txt")]
    r << [Dir.glob("**/*"), Dir.glob("**/*.rb"), Dir["d/**/*.rb"], Dir["{g,d}/*"], Dir["**/"], Dir["*/"], Dir["d/../g/*"], Dir["nope/*"], Dir["d"], Dir["d//x.rb"], Dir["./d/*"], Dir["[dg]*"], Dir["?"], Dir["*", "g/*"], Dir.glob(["g/*", "d/*"]), Dir["d/.*"], Dir["**/.hidden.rb"]]
    based = []
    r << [Dir.glob("*", base: "d") { |e| based << e }, based.sort, Dir.glob("**/*.rb", base: "d").sort, Dir.glob("*.nope", base: "d"), Dir.glob("*", base: "d/").sort]
    seen = []
    r << [Dir.foreach("d") { |e| seen << e }, seen.sort, Dir.foreach("d") { |e| break :stopped }, (Dir.foreach("nope") { |e| e } rescue $!.class)]
    r << [File.chmod(0600, "d/x.rb", "g/h.txt"), File.symlink?("d/x.rb"), File.delete("d/x.rb"), File.unlink("g/h.txt", "d/f.txt"), Dir.mkdir("m"), Dir.rmdir("m"), Dir.mkdir("m", 0700), Dir.unlink("m")]
    r << [FileUtils.rm_f("nope"), FileUtils.rm(["d/.hidden.rb"]), FileUtils.mkdir("q"), FileUtils.rm_r("q"), FileUtils.rm_rf(["d", "g"]), Dir.children(".")]
    File.open("lock", File::CREAT | File::RDWR, 0644) do |f|
      r << [f.flock(File::LOCK_EX), f.write("ab", "c"), f.fsync, f.fileno.is_a?(Integer), f.chmod(0600), f.path, f.closed?]
      f.flock(File::LOCK_UN)
    end
    w = File.open("w.txt", "w")
    w.puts("x", 1)
    w.print("y")
    w.close
    r << [w.closed?, w.close, File.read("w.txt"), File.read("lock")]
    File.open("w.txt", "a") { |f| f.write("z") }
    v = File.open("w.txt", "r+") { |f| [f.read(2), f.write("Q"), f.read] }
    r << [v, File.read("w.txt"), File.open("w.txt") { |f| [f.readline, f.readline, (f.readline rescue $!.class)] }]
    x = begin
      File.open("w.txt", "w") { |f| f.write("partial"); raise "boom" }
    rescue => e
      e.message
    end
    r << [x, File.read("w.txt"), File.open("w.txt", "wb") { |f| break 42 }, File.read("w.txt"), [File::SEPARATOR, File::ALT_SEPARATOR, File::PATH_SEPARATOR, File::LOCK_EX, File::LOCK_NB, File::CREAT, File::RDWR]]
    FileUtils.rm_rf(["lock", "w.txt"])
    File.write("s.txt", "12345")
    st = File.stat("s.txt")
    r << [st.size, st.file?, st.directory?, st.symlink?, st.class.to_s, st.mtime.is_a?(Time), st.atime.is_a?(Time), st.ctime.is_a?(Time),
          st.mtime == File.mtime("s.txt"), st.atime == File.atime("s.txt"), File.mtime("s.txt").is_a?(Time), File.mtime("s.txt").utc?,
          File.stat(".").directory?, File.stat(".").file?, File.lstat("s.txt").symlink?, File.lstat("s.txt").size,
          st.dev == File.lstat("s.txt").dev, st.ino == File.lstat("s.txt").ino, st.nlink, st.uid.is_a?(Integer), st.gid.is_a?(Integer), st.mode > 0,
          File.open("s.txt") { |f| [f.stat.size, f.lstat.size] }]
    r << [File.utime(Time.at(1_000_000_000), Time.at(1_234_567_890), "s.txt"), File.mtime("s.txt") == Time.at(1_234_567_890),
          File.mtime("s.txt").to_i, File.atime("s.txt").to_i, File.stat("s.txt").mtime.to_i, st.mtime == File.mtime("s.txt"),
          File.utime(0, 86400.5, "s.txt", "s.txt"), File.mtime("s.txt").to_f, File.stat("s.txt").atime.to_i,
          File.utime(nil, nil, "s.txt"), File.mtime("s.txt") > Time.at(1_234_567_890)]
    File.write("s.txt", "123")
    r << [File.stat("s.txt").size, File.mtime("s.txt") == File.stat("s.txt").mtime]
    r << File.open("s.txt", "rb") { |f| [f.mtime.class.to_s, f.mtime == File.mtime("s.txt"), f.atime == File.atime("s.txt")] }
    File.delete("s.txt")
    # File.realpath, ENV (a snapshot of the environment) and the Errno classes by name (rescue Errno::ENOENT)
    FileUtils.mkdir_p("rp/sub")
    r << [File.realpath("rp/sub/..") == File.join(cwd, "rp"), File.realpath("/"), File.realpath("rp/./sub/") == File.join(cwd, "rp/sub"),
          (File.realpath("rp/nope") rescue [$!.class.name, $!.message]), (File.realpath("rp/nope/x") rescue $!.class.name)]
    r << [begin; File.realpath("rp/nope"); rescue Errno::EACCES; :eacces; rescue Errno::ENOENT, Errno::ENOTDIR => e; e.message; end,
          begin; Dir.rmdir("rp"); rescue Errno::ENOENT; :enoent; rescue Errno::ENOTEMPTY, Errno::EEXIST => e; e.class.name; end,
          begin; File.size("nope"); rescue SystemCallError => e; e.is_a?(Errno::ENOENT); end, Errno::ECHILD.name,
          (begin; Errno::NOSUCHNAME; rescue NameError; :name_error; end)]
    FileUtils.rm_rf("rp")
    r << [ENV["PATH"] == ENV.fetch("PATH"), ENV["NFCXX_MRBBC_NO_SUCH_VAR"], ENV.fetch("NFCXX_MRBBC_NO_SUCH_VAR", "dflt"),
          ENV.key?("PATH"), ENV.key?("NFCXX_MRBBC_NO_SUCH_VAR"), ENV.to_h["PATH"] == ENV["PATH"], ENV["PATH"].to_s.empty?]
    r << Dir.children(".")
    $stdout.write(r.inspect)
  RUBY
  # Errno errors of the file system's calls: CRuby's message (the C function and the path) and class, in a working directory
  # with a file f and a directory d holding a file x
  fs_errors = {
    'size' => 'File.size("m")', 'delete' => 'File.delete("f", "m")', 'unlink_dir' => 'File.unlink("d")',
    'rename' => 'File.rename("m", "n")', 'readlines' => 'File.readlines("m")', 'chmod' => 'File.chmod(0o644, "m")',
    'entries' => 'Dir.entries("m")', 'children' => 'Dir.children("m")', 'mkdir' => 'Dir.mkdir("d")',
    'rmdir' => 'Dir.rmdir("m")', 'rmdir_full' => 'Dir.rmdir("d")', 'empty' => 'Dir.empty?("m")',
    'mkdir_p' => 'require "fileutils"; FileUtils.mkdir_p("f/x")', 'rm' => 'require "fileutils"; FileUtils.rm("m")',
    'fu_mkdir' => 'require "fileutils"; FileUtils.mkdir(["n", "d"])', 'mv' => 'require "fileutils"; FileUtils.mv("m", "n")',
    'touch' => 'require "fileutils"; FileUtils.touch("m/x")', 'open_flags' => 'File.open("m", File::RDONLY)',
    'open_dir' => 'File.open("d", "w")', 'readline_eof' => 'File.open("f") { |io| io.readline }',
    'write_reader' => 'File.open("f") { |io| io.write("x") }', 'read_writer' => 'File.open("n", "w") { |io| io.read }',
    'closed_write' => 'io = File.open("n", "w"); io.close; io.write("x")', 'exists' => 'File.exists?("f")',
    'join_type' => 'File.join("a", nil)', 'stat' => 'File.stat("m")', 'lstat' => 'File.lstat("m")',
    'mtime' => 'File.mtime("m")', 'atime' => 'File.atime("m")', 'stat_type' => 'File.stat(3)',
    'utime' => 'File.utime(0, 0, "f", "m")', 'utime_type' => 'File.utime("x", 0, "f")',
    'realpath' => 'File.realpath("m")', 'realpath_notdir' => 'File.realpath("/dev/null/x")', 'realpath_type' => 'File.realpath(3)'
  }
  fs_tree = lambda do |path|
    FileUtils.rm_rf(path)
    FileUtils.mkdir_p(File.join(path, 'd'))
    File.write(File.join(path, 'f'), '')
    File.write(File.join(path, 'd', 'x'), 'x')
  end
  fs_message = ->(text) { text.lines.first.to_s.chomp.sub(/\A.*?:\d+:in [`'][^']*': /, '').sub(/\A[^:]*: /, '').tr('`', "'") }   # (CRuby 3.3 quotes `so')
  # (MRBBC_UV_VALUES=4 checks one value layout: three runs side by side take a third of the time)
  ENV.fetch('MRBBC_UV_VALUES', '8 4 16').split.each do |value|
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
     [byte_io, "byte_io#{value}", [rom_file, lines_file]],
     [byte_io_scan, "byte_io_scan#{value}", [big_file]],
     [own_read, "own_read#{value}", [rom_file, lines_file]],
     [path_mutation, "path_mutation#{value}", [File.join(dir, "mutable#{value}.dat")]],
     [file_lines, "file_lines#{value}", [lines_file]], [children, "children#{value}", []],
     [processes, "processes#{value}", []], [marshal, "marshal#{value}", []],
     [driver_host, "driver_host#{value}", [FileUtils.mkdir_p(File.join(dir, "driver_host_cwd#{value}"))[0]]],
     [at_exit_order, "at_exit_order#{value}", []]].each do |src, name, args2|
      exe = build.call(value, name, [src], natives: name.start_with?('byte_io') ? %w[getbyte readbyte eof? eof pos tell pos= seek size read each_line getc] : [])
      ref = fixture.call("reference_#{name}", byte_mode + File.read(src))
      expected, expected_err, expected_status = Open3.capture3(RbConfig.ruby, ref, *args2, stdin_data: "input\x00bytes")
      actual, err, result = Open3.capture3(*(name.start_with?('byte_io_scan') ? ['timeout', '20'] : []), exe, *args2,
                                           stdin_data: "input\x00bytes")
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
    exe = build.call(value, "host_fs#{value}", [host_fs])
    ref = fixture.call("reference_host_fs#{value}", byte_mode + File.read(host_fs))
    cwd = File.join(dir, "cwd#{value}")
    rcwd = File.join(dir, "rcwd#{value}")
    [cwd, rcwd].each { |d| FileUtils.mkdir_p(d) }
    expected, expected_err, expected_status = Open3.capture3(RbConfig.ruby, ref, chdir: rcwd)
    actual, err, result = Open3.capture3(exe, chdir: cwd)
    check.call("host_fs differs: #{[actual, err, result.exitstatus].inspect} != #{[expected, expected_err, expected_status.exitstatus].inspect}",
               expected_status.success? && result.success? && actual == expected && err == expected_err)
    check.call('host_fs left files behind', Dir.children(cwd).empty? && Dir.children(rcwd).empty?)
    fs_errors.each do |name, source|
      src = fixture.call("fs_#{name}", source)
      exe = build.call(value, "fs_#{name}#{value}", [src])
      fs_tree.call(cwd)
      fs_tree.call(rcwd)
      _, expected_err, expected_status = Open3.capture3(RbConfig.ruby, src, chdir: rcwd)
      out, err, result = Open3.capture3(exe, chdir: cwd)
      check.call("fs_#{name} error layout #{value}: #{err.inspect} != #{expected_err.inspect}",
                 result.exitstatus == 1 && expected_status.exitstatus == 1 && out.empty? &&
                 fs_message.call(err) == fs_message.call(expected_err))
    end
    [cwd, rcwd].each { |d| FileUtils.rm_rf(d) }
    # without libuv the standard streams' output goes through stdio, as Kernel#puts does; their input and files need the host
    src = fixture.call('unhosted', '$stdout.write("ok")' + "\n" + '$stdin.read')
    exe = build.call(value, "unhosted#{value}", [src], false)
    out, err, result = Open3.capture3(exe)
    check.call('unhosted I/O was not refused', result.exitstatus == 1 && out == 'ok' && err.include?('MRBBC_HOST_IO=1'))
    # and a child process needs it too ($? stays nil)
    src = fixture.call('unhosted_child', '$stdout.write($?.inspect)' + "\n" + '`true`')
    exe = build.call(value, "unhosted_child#{value}", [src], false)
    out, err, result = Open3.capture3(exe)
    check.call('unhosted child was not refused', result.exitstatus == 1 && out == 'nil' && err.include?('MRBBC_HOST_IO=1'))
    src = fixture.call('unhosted_fork', '$stdout.write(Process.respond_to?(:fork).inspect)' + "\n" + 'fork { exit!(0) }')
    exe = build.call(value, "unhosted_fork#{value}", [src], false)
    out, err, result = Open3.capture3(exe)
    check.call("unhosted fork was not refused: #{[out, err]}", result.exitstatus == 1 && out == 'false' && err.include?('MRBBC_HOST_IO=1'))
  end
end
puts "bc2cpp mrbbc libuv runtime: #{checks} checks passed"
