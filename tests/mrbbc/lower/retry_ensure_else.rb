# retry in begin/rescue/else/ensure, and in a method body with ensure
$log = []
def a(n)
  t = 0
  begin
    t += 1
    raise "x" if t < n
    $log << :body
  rescue RuntimeError
    retry if t < 3
    :gave_up
  else
    :else
  ensure
    $log << :ens
  end
end
$t = 0
def b(n)
  $t += 1
  raise "y" if $t < n
  $t
rescue RuntimeError
  retry if $t < 3
  -1
ensure
  $log << :ens_b
end
[a(1), a(2), a(9), (($t = 0; b(1))), (($t = 0; b(2))), (($t = 0; b(9))), $log.size]
