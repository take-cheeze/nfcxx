# Kernel#format, sprintf and String#% (sprintf): flags, width, precision, *, and the d x o b f e g s p c conversions; the .want is CRuby's (mruby refuses %c of a longer String)
r = []
r << format("%d-%s", 3, "x") << sprintf("%05.1f|%-6s|%+d", 3.14159, "ab", 7) << format("%x %X %o %b %#x %#o %#b", 255, 255, 8, 5, 255, 8, 5)
r << "%.17g" % 0.1 << "%.17g" % 1.0e300 << "%g" % 1.0e-5 << "%e" % 12345.678 << "%10.3e|" % -1.5
r << "%s and %p" % ["str", "str"] << "%-5d|%5d|% d" % [42, -42, 3] << "%c%c" % [65, "BC"] << "%%%d%%" % 5
r << "%*d|%-*d|" % [4, 1, 4, 2] << "%.3s|%5.2s|" % ["abcdef", "xyz"] << "%08.3f" % -3.5 << "%+.2e" % 0.0
r << "%.0f %.0f %#.0f" % [2.5, 3.5, 2.0] << format("%s", [1, :a, nil]) << format("%p %p", nil, :sym) << format("%3d%%", 50)
r << (begin; format("%d %d", 1); rescue ArgumentError => e; e.message; end)
r << (begin; format("%d", nil); rescue TypeError => e; e.message; end)
r << format("%f", 1) << format("%d", 3.99) << format("%d", -3.99) << format("%.2f", 1 << 70) << format("%x", 1 << 40)
r
