# the cause of an exception raised again, or while another is rescued: never a cycle
def chain(e)
  r = []
  while e
    r << e.message
    break r << "..." if r.size > 6
    e = e.cause
  end
  r
end
def t = begin; yield; rescue => e; p chain(e); end
# the cause raised again while the exception that wraps it is rescued
t { begin; begin; raise "a"; rescue; raise "b"; end; rescue => b; raise b.cause; end }
t { begin; begin; begin; raise "a"; rescue; raise "b"; end; rescue; raise "c"; end; rescue => c; raise c.cause.cause; end }
t { begin; raise "a"; rescue => a; raise a; end }
t { begin; raise "a"; rescue => a; begin; raise "b"; rescue; raise a; end; end }
t { begin; raise "a"; rescue => a; begin; raise "b"; rescue => b; begin; raise a; rescue; raise b; end; end; end }
x = RuntimeError.new("x")
t { begin; raise "a"; rescue; raise x; end }
t { begin; raise "z"; rescue; raise x; end }
y = RuntimeError.new("y"); w = RuntimeError.new("w")
t { raise y, cause: w }
begin; raise w, cause: y; rescue => e; p e.class, e.message; end
t { raise y, cause: nil }
begin; begin; raise "in"; ensure; begin; raise "k"; rescue; end; end; rescue => e; p chain(e); end
