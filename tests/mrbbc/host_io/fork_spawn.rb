# A child of fork that starts a process of its own: in a program that has started none yet (the child makes the first
# libuv loop there is), and again after the parent has started one (the child renews the parent's loop).
def forked
  r, w = IO.pipe
  $stdout.flush
  pid = fork do
    r.close
    w.write yield
    w.close
    $stdout.flush
    exit!(3)
  end
  w.close
  text = r.read
  r.close
  Process.wait(pid)
  [text, $?.exitstatus]
end
p forked { `echo first`.chomp + (system("exit 4") ? " ok" : " #{$?.exitstatus}") }
p forked { "none" }
p `echo parent`
p forked { `echo second` }
p forked { IO.popen(%w[echo third], &:read) }
p system("exit 0")
