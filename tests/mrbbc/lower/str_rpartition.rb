result = ["a@b@c".rpartition("@"), "a@b".rpartition("missing"), "abc".rpartition(""), "".rpartition(""), "".rpartition("x"), "ababa".rpartition("aba"), "a@".rpartition("@"), "@b".rpartition("@"), "abc".partition(""), "abc".partition("missing")]
result
