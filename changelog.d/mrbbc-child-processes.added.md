- mrbbc's libuv runtime starts child processes: Kernel's backticks (and `%x()`), `system` and `spawn` (a command line
  through `/bin/sh -c` when it has shell metacharacters, as CRuby decides, else exec'd; argv; an environment Hash;
  `chdir:`, `unsetenv_others:`, system's `exception:`), `Process.pid`, `wait`, `waitpid`, `wait2` (with `WNOHANG`) and
  `last_status`, and `Open3.capture2`, `capture2e` and `capture3` (`stdin_data:`, `binmode:`, `chdir:`), on `uv_spawn`
  and its pipes. `$?` is the last child's `Process::Status` (`success?`, `exitstatus`, `exited?`, `signaled?`, `termsig`,
  `pid`, `to_i`, `==`, and CRuby's `inspect`/`to_s`), nil before any and without the host. A missing command is
  Errno::ENOENT for backticks and spawn, nil for system. The runtime's Errno classes now own their names (one made for an
  error code kept a pointer to a stack buffer).
