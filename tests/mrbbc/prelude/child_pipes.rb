# IO.pipe, Open3.popen3 and its kin, Process.detach and Process.kill
require "open3"
Open3.popen3({ "A" => "1" }, "echo $A; cat; echo err >&2; exit 3", pgroup: true) { |i, o, e, w|
  i.write("x\n"); i.close
  r = Thread.new { o.read }; q = Thread.new { e.read }
  p w.join(5).nil?, w.pid > 0, r.value, q.value, w.value.success?, w.value.exitstatus }
r, w = IO.pipe; w.write("z\ny"); w.close; p r.gets, r.read, r.read.encoding
r.close; p r.closed?
p Open3.popen3("true") { 5 }
begin; Open3.popen3("/nonexistent/x", "1"); rescue Errno::ENOENT; p :enoent; end
i, o, t = Open3.popen2("tr", "a-z", "A-Z"); i.puts "abc"; i.close; p o.read, t.value.class, t.class
i, o, t = Open3.popen2e("echo a; echo b >&2", chdir: "/"); p o.each_line.to_a, t.value.to_i
p IO.pipe { |a, b| b << "k"; b.close; a.read }
x = Open3.popen3("sleep 5", pgroup: true) { |*_, w| p w.join(0.02); Process.kill("KILL", -w.pid); w.value.termsig }
p x
Process.kill(0, Process.pid)
begin; Process.kill(:TERM, 99999999); rescue SystemCallError => e; p e.class; end
begin; Process.kill(:NOPE, 1); rescue ArgumentError => e; p e.message; end
