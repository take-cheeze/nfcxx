# %-formatting: the format string is parsed once and cached per Str*, rendering stays runtime.
print("%s=%d" % ("x", 42))
print("%05.2f" % 3.14159, "%-8s|" % "ab", "%x %X %o" % (255, 255, 8))
print("%*d" % (6, 42), "%.*f" % (2, 1.5), "100%%")
print("%(name)s is %(age)d" % {"name": "Ada", "age": 36})
print("%r %a" % ("s", "é"))
print("%c" % 65, "%s" % None, "%d" % 3.7)
for bad in ("%d", "%s %s", "%(x)s"):
    try:
        print(bad % ())
    except (TypeError, KeyError) as e:
        print(type(e).__name__)
try:
    "%q" % 1
except ValueError as e:
    print("ValueError")
