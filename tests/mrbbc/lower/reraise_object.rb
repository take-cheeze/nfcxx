class E < StandardError; end
def f(x)
  begin
    raise E, "again" if x
    "ok"
  rescue E => e
    raise e
  end
end
def h
  f(true)
rescue E => e
  "h:" + e.message
end
h
