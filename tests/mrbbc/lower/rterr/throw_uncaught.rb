# throw with no catch of its tag: UncaughtThrowError (CRuby's error; the pinned mruby has no throw)
def go = catch(:other) { throw :top, 1 }
go
