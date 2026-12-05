# An error that no rescue of an ensure with further rescues takes: the inner rescue lets it through, the ensure clause (with a
# rescue of its own that catches another error) runs, and the error is uncaught.
$log = []
def run
  begin
    raise ArgumentError, "not mine"
  rescue TypeError
    $log << :wrong
  end
ensure
  begin
    raise TypeError, "cleanup"
  rescue TypeError
    $log << :cleaned
  end
end
run
