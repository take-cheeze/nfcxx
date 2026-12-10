- nfcast-py: runs on 32-bit hosts (`-m32`) and in wasm (`tests/nfcast-py/run_wasm.sh`, under node), and compiles for the PSP
  and the Wio Terminal without exceptions or RTTI (`tests/nfcast-py/cross_check.sh`). `State::heap_limit` makes running out
  of the limit a `MemoryError` in Python. Bytecode images: `State::compile_to_bytes` and `exec_bytes`, the same bytes on every
  target, with damaged images refused.
