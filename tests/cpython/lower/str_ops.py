s = "  Hello, NumPy world  "
words = s.split()
x = None
xs = [3, 1, 2]
xs.sort()
xs.insert(0, 9)
xs.remove(2)
result = (words, ",".join(words), s.strip(), s.lower(), s.upper(), s.replace("o", "0"), "a,b,,c".split(","),
          "a b c".split(" ", 1), s.startswith("  H"), s.endswith(("x", "  ")), s.find("NumPy"), s.count("o"),
          "py" in "numpy", 3 in [1, 2, 3], 4 not in (1, 2), 2 in range(0, 10, 2), x is None, x is not None,
          xs, xs.index(3), xs.count(9), "-".join(str(i) for i in []) if False else "-".join([str(i) for i in xs]),
          s.lstrip(), s.rstrip(" d"), [1, 2, 3, 4][::2], "abc" * 0)
