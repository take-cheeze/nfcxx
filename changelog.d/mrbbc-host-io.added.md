- mrbbc: a compiled program can use `IO.popen`, `IO.pipe`, `IO.for_fd`, `fork`, `syscall`, `File.readlink`, line reads on a
  descriptor (`gets`, `each_line`, `eof?`, `readpartial`), `in:` redirections and a writable `ENV`, and the `json` library,
  parsed by nfcpoly (`tests/bc2cpp/mrbbc_host_io.rb`, `docs/notes/mrbbc-pathb.md`).
