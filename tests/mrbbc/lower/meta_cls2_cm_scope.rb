class C; def self.const_missing(n) = "missing #{n}"; end
C::Foo
