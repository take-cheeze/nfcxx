- Path B (QBE): a caught exception thrown from a call that passes arguments on the stack no longer corrupts the
  catching function's caller. The landing pad ran with the call's outgoing arguments still on the stack, so the
  epilogue restored callee-saved registers from them; pads now reset the stack pointer from the frame pointer (amd64
  and arm64). Seen in dn2cpp's StringCore sample. `tests/cases/eh_catch_after_stack_args_call.cpp`.
