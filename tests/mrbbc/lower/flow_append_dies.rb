# far_append where registers die at the append: their clears stand before the jump past it, on a line of their own
def say(*a) = puts(a.map(&:to_s).join("|"))
def path(name)
  name = name.to_path if !name.is_a?(String) && name.respond_to?(:to_path)
  raise TypeError, "no implicit conversion of #{name.nil? ? "nil" : name.class} into String" unless name.is_a?(String)
  name
end
def tell(name, i)
  while i > 0
    x = name.to_s.sub("a", "b") if !name.nil? && i > 1
    say(x, "of #{name.nil? ? "nil" : name.class} into #{i}") unless i == 7
    say(name)
    i -= 1
  end
end
def wide(a, b)
  t = [a, b, a.to_s, b.to_s].join("-") if a
  say(1, 2, "x#{a.nil? ? "nil" : a.class}y")
  say(b)
end
[nil, 1, "s"].each { |v| begin; p path(v); rescue TypeError => e; puts e.message; end; tell(v, 3); wide(v, 2) }
