- mrbbc runtime with worker threads: a String literal that is an argument (`s.count("(")`), met first in a ThreadRactor, was
  kept in its site's cell with nothing to keep it alive, and the site used it after a collection; it is the thread's own now.
  A frozen literal evaluated while a ThreadRactor runs is one String for its thread (it was a new one at every evaluation), a
  slice of a String that shares its bytes already shares them in a ThreadRactor too, a ThreadRactor may be the first to open a
  file ("can't change a method while a ThreadRactor runs" before), and `super`, `respond_to?` and the escape epoch no longer
  share a variable between threads. CI runs `tests/mrbbc/lower/thread_ractor_*` now, also under ThreadSanitizer.
