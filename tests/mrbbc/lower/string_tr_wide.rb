# String#tr with a non-ASCII set (URI::Schemes.escape: `tr(".+-", "\u01C0\u01C1\u01C2")`) and back (compared by bytes)
e = "\u01C0\u01C1\u01C2"
out = "a.b+c-d".tr(".+-", e)
back = out.tr(e, ".+-")
[out.bytes, back, "h\u00e9llo".tr("\u00e9", "e"), "abc".tr("a-c", "\u00e0-\u00e2").bytes, "aabb".tr_s("ab", "\u00e9").bytes]
