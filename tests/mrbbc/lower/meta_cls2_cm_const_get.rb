class C; Y = 7; def self.const_missing(n) = "missing #{n}"; end
[C.const_get(:Y), C.const_get(:Z), C::W]
