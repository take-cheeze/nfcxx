- mrbbc's `sleep` measures the time it slept on the monotonic clock and rounds it down to whole seconds, so `sleep(0)` is
  always 0: it took `time(NULL)` at the start and the end, which counted a second whenever the call straddled a second's
  boundary (an intermittent failure of `tests/mrbbc/lower/send0_more_preds.rb` on a loaded machine).
