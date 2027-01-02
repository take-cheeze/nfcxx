# String subscripts through the quickened BINARY_SUBSCR form: ASCII (interned one-char strings) and
# multi-byte UTF-8, negative indices, out-of-range IndexError, and a kind switch at one site.
def run():
    s = "hello"
    for i in range(3):
        print(s[i], s[-1])
    u = "aé中b"
    for i in range(4):
        print(u[i])
    print(u[-2])
run()
try:
    "abc"[3]
except IndexError as e:
    print("IndexError")
xs = [10, 20]
for i in range(2):
    print(xs[i])
print("xy"[1])
