# $! in an ensure clause of a function with several ensures (several_ensures) is the pending error, which that clause does not
# push yet: refused (an ensure alone's clause tracks it, tests/bc2cpp/mrbbc_ensure_errinfo.rb).
def f
  begin
    begin
      raise "x"
    ensure
      $log << $!
    end
  ensure
    $log << :outer
  end
end
$log = []
begin
  f
rescue
end
$log.size
