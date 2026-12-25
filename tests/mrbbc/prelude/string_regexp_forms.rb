# partition, rpartition, rindex, byteindex and []= of a Regexp
def try(n) = (p [n, yield]) rescue puts("#{n} #{$!.class}")
try(1) { "aqb".partition(/(q)/) }
try(2) { "aqbqc".rpartition(/(q)/) }
try(3) { "aqbqc".rindex(/(q)/) }
try(4) { "aqbqc".rindex(/(q)/, 2) }
try(5) { +"aqb".slice!(/(q)/) }
try(6) { "aqb".gsub(/(q)/, "q" => "r") }
try(7) { "aqb".byteindex(/(q)/) }
try(8) { s = +"aqb"; s[/(q)/] = "z"; s }
try(10) { "aqb".rpartition(/z/) }
try(12) { x = "ab" =~ /(b)/; y = "aqbq".rpartition(/(q)/); [x, y, $1, $~.begin(0)] }
"index" =~ /(\w+)/
p [$1, "k: v: w".rpartition(/:\s*/), "aXbX".rindex(/x/i, -2)]
