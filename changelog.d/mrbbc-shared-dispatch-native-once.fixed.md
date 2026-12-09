- mrbbc under `--shared-dispatch`: a call whose name has several program methods (or a run-time accessor or a
  `define_method` body as well) and a native method ran the native method twice, once from the shared dispatcher and once
  from the native hook after it. A native `initialize` ran twice on `new`, so StringIO's second run took its reopen path
  (`String#replace`, which the closed world does not have). `run_native_program.sh` takes `MRBBC_BC2CPP_FLAGS`, and CI
  runs it with the shared dispatch.
