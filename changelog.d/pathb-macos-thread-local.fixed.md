- Path B on macOS: a C++ `thread_local` variable of another unit links ("thread-local initialization routine" was undefined), also with
  objects that clang made.
- Path B on macOS: an `extern __thread` variable, and C's `extern _Thread_local`, is read from the thread's copy. The program read and wrote
  the variable's descriptor instead.
- `qbe-as`: writing a Mach-O file no longer shifts a 64-bit value by 64 bits and more. A Path B build of it stopped there.
- Path B can write code for an Intel Mac (`PATHB_QBE_TARGET=amd64_apple`), `thread_local` included; it is tested under Rosetta. The
  register-saving entry of a `thread_local` wrapper is also made without unwind tables.
