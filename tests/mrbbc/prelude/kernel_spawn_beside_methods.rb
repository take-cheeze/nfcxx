# Kernel's spawn, system and exec called bare in a program where a class has methods of the names
class Pod
  def spawn(*args) = [:pod, args.size]
  def system(*args) = :pod_system
  def exec(*args) = :pod_exec
  def all = [spawn(1, 2), system("x"), exec("y")]
end
class Runner
  def start(*cmd, opts) = Process.wait2(spawn(*cmd, opts))[1].exitstatus
  def plain(cmd) = Process.wait2(spawn(cmd))[1].exitstatus
  def ask(*cmd) = system(*cmd)
  def replace = Process.wait2(Process.fork { exec("exit 4") })[1].exitstatus
end
p Pod.new.all
$stdout.flush
r, w = IO.pipe
run = Runner.new
p run.start("sh", "-c", "echo hello; exit 7", { out: w }), run.plain("exit 2")
w.close
p r.read, run.ask("true"), run.ask("sh", "-c", "exit 1"), system("exit 0"), run.replace
p run.start({ "WORD" => "w" }, "test \"$WORD\" = w", {})
