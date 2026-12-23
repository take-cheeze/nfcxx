- pathb: an `extern thread_local` object of class type is constructed when another unit uses it first. The IR passes dropped the
  `_ZTH` function of the unit that defines it, since only the other unit called it.
