# An ensure inside a rescue inside an ensure in one method: two ensures in one catch table (several_ensures, nested mode's
# regions; ensure_several.rb). Once refused (err/).
def f(x)
  begin
    begin
      begin
        raise ArgumentError, "x" if x == 1
      ensure
        $log << :inner
      end
    rescue ArgumentError
      $log << :rescued
    end
  ensure
    $log << :outer
  end
end
$log = []
f(1)
$log
