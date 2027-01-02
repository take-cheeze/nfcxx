# Sequence repetition (Q_REPEAT): str/list/tuple * int, either order, after feedback. A kind switch
# at one site re-profiles; a string concatenation at the same site is a different class.
def run():
    s = ""
    for i in range(5):
        s = "ab" * 2
    print(s)
    print(3 * "x", "y" * 0, "z" * -1)
    xs = []
    for i in range(4):
        xs = [1, 2] * 2
    print(xs)
    t = ()
    for i in range(3):
        t = (1,) * 3
    print(t)
    print("a" + "b" * 2)
run()
