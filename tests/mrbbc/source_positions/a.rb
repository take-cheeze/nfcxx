def where
  caller(0, 3)
end

def outer
  where
end

def in_block
  r = nil
  [1].each { r = where }
  r
end

def rescued
  begin
    raise "x"
  rescue
    where
  end
end

def boom
  raise ArgumentError, "b"
end
