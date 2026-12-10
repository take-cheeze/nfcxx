- `prof2sql`: a relative call target in callgrind output is read relative to the last cost line, not to the previous call's
  target, so a recursive function whose first recorded call is written relative (after an absolute call to another function)
  gets its right entry address and its `self_instructions`.
