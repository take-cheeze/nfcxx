# spawn(*cmd, opts): the options as a last argument, Open3's own way to call it
def run_it(cmd, opts)
  pid = spawn(*cmd, opts)
  Process.wait2(pid)[1].exitstatus
end
r, w = IO.pipe
$stdout.flush
p run_it(["sh", "-c", "echo out; echo err >&2; exit 5"], { out: w, err: File::NULL, pgroup: true })
w.close
p r.read
p run_it([{ "A_WORD" => "1" }, "exit $A_WORD"], {})
