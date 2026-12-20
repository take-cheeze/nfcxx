class Pos
  def lineno
    :mine
  end
end
def where
  caller_locations(1, 1).first
end
loc = where
[Pos.new.lineno, loc.lineno.class, loc.path.class]
