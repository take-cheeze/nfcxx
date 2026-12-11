- mrbbc: libuv is a replaceable host backend. `MRBBC_HOST_IO=1` turns host I/O on, `MRBBC_HOST_BACKEND` picks `libuv`
  (default), `posix` or a C file of your own, and `mrbrt_host_default.c` fills in what that file does not define. The
  runtime no longer calls POSIX itself outside the backend.
