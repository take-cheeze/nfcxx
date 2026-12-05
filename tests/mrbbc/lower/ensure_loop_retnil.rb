# An ensure in a loop that ends its method (the method's code ends with RETNIL, no RETURN after the ensure clause): the
# clause runs on each pass, a return out of the body leaves after it, and the loop's fall-out gives nil.
$log = []
def worker(jobs)
  done = false
  while !done
    work = jobs.shift
    if work
      begin
        return [:early, work] if work == :stop
        $log << work
      ensure
        $log << [:after, work]
      end
    end
    done = jobs.empty?
  end
end
[worker([1, 2]), worker([3, :stop, 4]), $log]
