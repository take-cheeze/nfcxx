# Kernel#Integer of a String: sign, surrounding space, base prefixes (0 for octal when no base is given), underscores
# between digits, and an explicit base; a bad string raises ArgumentError (the result names the class: mruby words
# its message differently).
def conv(s, b)
  begin
    b.nil? ? Integer(s) : Integer(s, b)
  rescue ArgumentError => e
    "ArgumentError"
  rescue TypeError => e
    "TypeError"
  end
end
vals = [conv("12", nil), conv("-7", nil), conv("  42  ", nil), conv("0x1f", nil), conv("0b101", nil), conv("0o17", nil),
        conv("017", nil), conv("1_000", nil), conv("1__0", nil), conv("abc", nil), conv("", nil), conv("08", nil),
        conv("12", 10), conv("1f", 16), conv("0x1f", 16), conv("z", 36), conv("0", nil), conv("+5", nil), conv(nil, nil),
        conv("9223372036854775807", nil)]
vals
