# A retry in a rescue clause of a begin/rescue/ensure: the rescue region jumps back to the start of the body.
$log = []
def conn(n)
  tries = 0
  begin
    tries += 1
    $log << :body
    raise ArgumentError, "bad" if tries < n
    :done
  rescue ArgumentError => e
    $log << :rescue
    retry if tries < 3
    raise e
  ensure
    $log << :ensure
  end
end
r = [conn(1), conn(3)]
e = begin; conn(9); rescue ArgumentError => x; x.message; end
[r, e, $log.size, $log.count(:ensure)]
