- Path B `--profile`: a dynamic link no longer passes `-Wl,--wrap=malloc,...` (the runtime's `nfcxx_alloc.c` defines `malloc`
  itself, so `__wrap_malloc` was undefined and the link failed); a `-static` link takes `nfcxx_alloc_wrap.c` with the wraps.
