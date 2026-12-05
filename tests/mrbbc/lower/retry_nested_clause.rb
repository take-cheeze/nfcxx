# A retry in a rescue nested in the rescue clause it retries: the inner region leaves through its trampolines, and the outer
# region is entered again.
$tries = 0
def parse(v)
  begin
    $tries += 1
    raise ArgumentError, "ascii only" if v.include?("!")
    [:ok, v]
  rescue ArgumentError => e
    if e.message == "ascii only"
      begin
        raise TypeError, "cannot encode" if v == "!!"
        v = v.delete("!")
        retry
      rescue TypeError
        [:failed, v]
      end
    end
  end
end
[parse("a"), parse("b!"), parse("!!"), $tries]
