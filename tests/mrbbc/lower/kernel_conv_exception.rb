# Integer(x, exception: false), Integer(x, base, exception: false) and Float(x, exception: false) as self calls
# (Discourse's active_support_type_extensions/array.rb, site_settings/type_supervisor.rb and topics_filter.rb): a value
# that does not convert is nil; exception: true raises as without it. Then CRuby's TypeErrors of the kinds with no
# conversion, the base forms, and the messages of the errors.
def err
  yield
rescue => e
  "#{e.class}: #{e.message}"
end
vals = ["12", "x", nil, :a, 1.9, "0x1f", " 7 ", "1.5", [1], {}, 3]
r = []
r << vals.map { |item| Integer(item, exception: false) || item }
r << ["10", "z", "ff", nil].filter_map { |v| Integer(v, 16, exception: false) }
r << vals.reject { |v| v == "0x1f" }.map { |v| Float(v, exception: false) }
r << %w[1_000.5 .5 1. 1e5_0 1__0 _1 1e Infinity NaN +.5 1.5_5 0b1].map { |s| Float(s, exception: false) }
r << Integer(Float::NAN, exception: false)
r << Integer(-Float::INFINITY, exception: false)
r << Integer(10, 2, exception: false)
r << Integer("12", exception: true)
r << Float("2.5", exception: true)
r << err { Integer("x", exception: true) }
r << err { Integer(:a) }
r << err { Integer(true) }
r << err { Integer([1]) }
r << err { Integer(nil) }
r << err { Integer(Object.new) }
r << err { Integer(10, 2) }
r << err { Integer("10", 1) }
r << err { Integer("10", 37, exception: false) }
r << err { Integer("10", "2") }
r << err { Integer("10", nil) }
r << Integer("10", 2.9)
r << err { Float(:a) }
r << err { Float(false) }
r << err { Float("") }
r << err { Float("abc") }
r << err { Float(nil) }
r << err { Integer("1", foo: 1) }
r << err { Integer("1", exception: nil) }
r << err { Float("1", exception: 0) }
r
