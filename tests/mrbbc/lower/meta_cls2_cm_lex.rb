class C; def self.const_missing(n) = "missing #{n}"; def t = Foo; end
[C.new.t, C.const_get(:Bar)]
