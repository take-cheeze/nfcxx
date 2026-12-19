# Lowering check for IO#reopen (1 and 2 args, path and IO/File) and IO#clone
def redirect_streams
  old_stdout = $stdout.clone
  old_stderr = $stderr.clone
  $stdout.reopen("/dev/null", "w")
  $stderr.reopen(File.new("/dev/null", "w"))
  $stdout.reopen(old_stdout) if old_stdout
  $stderr.reopen(old_stderr) if old_stderr
end

:reopen_lowered
