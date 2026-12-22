# $10 and up are numbered references, $-w is $VERBOSE, $> is $stdout, and $, and $\ read as their default nil. The .want is CRuby's.
"abcdefghijklm" =~ /(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)(l)/
groups = [$1, $9, $10, $11, $12, $13]
nested = "xy" =~ /(x)(y)/ ? [$1, $2, $10] : nil
result = [groups, nested, $-w.equal?($VERBOSE), $,, $\, $>.equal?($stdout)]
result
