# alias of global variables (English.rb) as a file's own statement. Compiled with --mruby41; the .want is CRuby's.
alias $ERROR_INFO $!
alias $OFS $,
alias $MATCH $&
alias $PREMATCH $`
alias $total $count
alias $grand $total
$count = 1
$grand += 1
def boom_text
  raise "boom"
rescue
  $ERROR_INFO.message
end
out = [$count, $total, $grand, boom_text]
"hello world" =~ /o w/
out += [$MATCH, $PREMATCH, $OFS]
result = out
result
