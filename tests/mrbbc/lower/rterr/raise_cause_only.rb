# raise with only cause: (CRuby's ArgumentError)
e = (raise "x" rescue $!)
raise cause: e
