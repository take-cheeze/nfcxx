# Pipes, children, ENV, fork and syscall of the hosted runtime (tests/bc2cpp/mrbbc_host_io.rb compares this with CRuby).
def show(label) = puts("#{label}: #{yield.inspect}")
def error(label)
  yield
  puts "#{label}: no error"
rescue SystemCallError, IOError, TypeError, ArgumentError => e
  puts "#{label}: #{e.class}"
end

File.symlink("some/target", "link")
show("readlink") { File.readlink("link") }
error("readlink of no link") { File.readlink("missing") }

r, w = IO.pipe
w.puts "one", "two"
w.write "three"
w << "-" << 4
w.close
show("closed") { [w.closed?, r.closed?] }
show("gets") { [r.gets, r.eof?, r.read(2), r.getbyte, r.gets, r.gets, r.eof?] }
r.close
error("read closed") { r.gets }
show("pipe block") { IO.pipe { |a, b| b << "x\ny"; b.close; a.read } }

r, w = IO.pipe
r.close
error("no reader") { w.write("lost") }
w.close

long = "abc" * 40_000 + "\nrest"
r, w = IO.pipe
pid = Process.spawn("cat big; printf end", out: w) if File.write("big", long)
w.close
show("long line") { [r.gets.size, r.read] }
r.close
Process.wait(pid)
show("status") { $?.success? }

show("popen") { IO.popen("echo hi; exit 3") { |io| [io.read, io.pid.class] } }
show("popen status") { $?.exitstatus }
show("popen argv") { IO.popen(["echo", "a  b", "$HOME"], &:read) }
show("popen env") { IO.popen({ "POPEN_X" => "1" }, ["sh", "-c", 'echo "$POPEN_X"']).read }
show("popen env in argv") { IO.popen([{ "POPEN_Y" => "2" }, "sh", "-c", 'echo "$POPEN_Y"; echo e >&2', { err: File::NULL }]) { |io| io.read } }
show("popen err") { IO.popen(["sh", "-c", "echo o; echo e >&2"], err: [:child, :out]) { |io| io.read } }
show("popen chdir") { IO.popen("pwd", chdir: "/", &:read) }
error("popen missing") { IO.popen(["no-such-command-here"]) }
# Marshal on an IO: after a line read ahead, and through a child
r, w = IO.pipe
w.puts "head"
Marshal.dump([1, "two"], w)
Marshal.dump({ three: 3.0 }, w)
w << "tail"
w.close
show("marshal after gets") { [r.gets, Marshal.load(r), Marshal.load(r).to_a, r.read] }
show("marshal popen") { IO.popen("cat", "r+") { |io| Marshal.dump(%i[a b], io); io.close_write; Marshal.load(io) } }
r, w = IO.pipe
r.close
error("marshal no reader") { Marshal.dump(1, w) }

IO.popen("cat", "r+") do |io|
  io.puts "ping"
  show("r+ gets") { io.gets }
  io.write "tail"
  io.close_write
  show("r+ rest") { io.read }
  error("r+ closed side") { io.write("x") }
end
$stdout.flush
IO.popen("cat", "w") { |io| io.puts "through cat" }
lines = []
IO.popen("printf 'a\\nb\\r\\nc'") { |io| io.each_line(chomp: true) { |l| lines << l } }
show("each_line") { lines }
show("break") { IO.popen("yes") { |io| break io.gets } }
error("raise closes") { IO.popen("cat", "r+") { |io| $kept = io; raise IOError, "out" } }
show("raise closed") { $kept.closed? }

# ENV writes reach the children
ENV["HOST_IO_A"] = "first"
value = +"mutable"
ENV["HOST_IO_B"] = value
value << "!"
show("env") { [ENV["HOST_IO_A"], ENV["HOST_IO_B"], ENV.fetch("HOST_IO_A"), ENV.key?("HOST_IO_B")] }
show("env child") { `echo "$HOST_IO_A $HOST_IO_B"` }
ENV["HOST_IO_A"] = nil
ENV.delete("HOST_IO_B")
show("env gone") { [ENV["HOST_IO_A"], ENV.key?("HOST_IO_A"), `echo "[$HOST_IO_A$HOST_IO_B]"`] }
copy = ENV.to_h
copy["HOST_IO_C"] = "copy"
show("env copy") { ENV["HOST_IO_C"] }
error("env type") { ENV["HOST_IO_A"] = 1 }
error("env key type") { ENV[:a] = "1" }
error("env name") { ENV["A=B"] = "1" }

# redirections
File.write("input", "from file\n")
show("in: path") { system("cat", in: "input", out: "copied") && File.read("copied") }
File.open("input") { |f| f.close }
show("in: pipe") do
  a, b = IO.pipe
  b.write "piped"
  b.close
  system("cat", in: a, out: "copied")
  a.close
  File.read("copied")
end
show("both") { system("echo o; echo e >&2", [:out, :err] => "both") && File.read("both") }
error("in: missing") { system("cat", in: "no-file") }

# descriptors
r, w = IO.pipe
again = IO.for_fd(w.fileno, "w")
again.write "by number"
again.close
show("for_fd") { r.read }
error("for_fd bad") { IO.for_fd(999) }

# fork
at_exit { puts "at_exit" }
$stdout.flush
r, w = IO.pipe
pid = fork do
  r.close
  w.write "child"
  w.close
  $stdout.flush
end
w.close
show("fork") { r.read }
show("fork wait") { [Process.wait(pid) == pid, $?.exitstatus] }
pid = fork { exit!(7) }
show("fork status") { Process.wait2(pid)[1].exitstatus }
pid = Process.fork
exit!(9) if pid.nil?
show("Process.fork") { Process.wait(pid); $?.exitstatus }
error("no child") { Process.wait(pid) }

begin
  pid = fork do
    $stderr.reopen("child-error")
    raise ArgumentError, "in the child"
  end
rescue ArgumentError
  puts "the child must not get here"
end
Process.wait(pid)
show("fork raise") { [$?.exitstatus, File.read("child-error").include?("in the child (ArgumentError)")] }
exit
