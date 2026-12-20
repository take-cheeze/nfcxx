mrbbc: the native extensions of the ActiveRecord closed program come from the CRuby layer, the real C extensions unmodified.
`scripts/mrbbc-cx-ext.rb --build date,bigdecimal,digest,etc,zlib,strscan PROGRAM.rb -o OUT` lowers a program with the gems' own Ruby
parts (`date.rb`, `bigdecimal.rb`, `digest.rb`) and links date 3.6.0, bigdecimal 4.1.4, digest 3.2.1 (MD5, SHA1, SHA2, RMD160), etc, zlib
(against libz) and strscan; the program's `require` runs each extension's Init (`require 'bigdecimal.so'`, `digest/md5` ...). Each has a
layer test that matches CRuby (`cruby_compat/test/date_rb`, `bigdecimal_rb`, `digest`, `etc`, `zlib`), and `tests/bc2cpp/mrbbc_cx_ext.rb`
builds one program with all six. `scripts/mrbbc-gem-sources.rb --report --cx-exts FILE` says which left-out `.so` files an extension
provides. The audit note's native-extension table is rewritten with what the AR boot does with each at load time (Psych and OpenSSL are
classified, not implemented). Runtime: `Array#sort`, `min` and `max` of objects with `<=>` (a native class's), `(1..).bsearch`,
`[Rational(1, 2)].inspect`, `class Integer < Numeric` (the restated core superclass), and `Math.sqrt` in a program that defines `sqrt`
(the lowering skipped the builtin).
