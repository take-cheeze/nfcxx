def wrap(*a)
  Array(*a)
end

out = [wrap(42), wrap([1, 2]), wrap(nil)]

begin
  wrap
rescue ArgumentError => e
  out << "err0:#{e.class}"
end

begin
  wrap(1, 2)
rescue ArgumentError => e
  out << "err2:#{e.class}"
end

out
