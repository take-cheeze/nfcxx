# An ensure inside a rescue inside an ensure in one method: two ensures in one catch table, which is not lowered yet (one
# ensure with any rescues around or in it is; rescue_around_ensure.rb).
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
