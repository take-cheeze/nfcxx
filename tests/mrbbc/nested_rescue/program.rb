# Nested rescue (tests/bc2cpp/mrbbc_nested_rescue.rb): a rescue inside a rescue clause, a rescue inside a rescue's body, and
# the same inside a block. Each form prints its outcome; $! is compared after each inner clause. The program ends with 0.

class NestOuter < StandardError
end

class NestInner < StandardError
end

# a rescue clause that holds a begin/rescue: the inner clause catches its own region, $! is the outer exception again after it
def clause_inline(x)
  raise NestOuter, "outer" if x == 1
  raise "plain" if x == 2
  "none"
rescue => e
  inner = begin
    raise NestInner, "inner"
  rescue NestInner => f
    "inner #{f.message} / #{$!.message}"
  end
  "#{e.message} then #{inner} then #{$!.message}"
end

# an error raised from the inner rescue's body propagates to the outer clause's own region
def clause_inline_raise(x)
  raise "first" if x
  "none"
rescue => e
  begin
    raise NestInner, "second"
  rescue TypeError
    "wrong"
  end
end

# an error from a clause's inner begin propagates out of the method's region when nothing catches it
def outer_of_clause(x)
  begin
    raise "first" if x
    "none"
  rescue => e
    begin
      raise NestInner, "second"
    rescue TypeError
      "wrong"
    end
  end
rescue NestInner => g
  "outer #{g.message} #{$!.message}"
end

# $! after the inner clause is the outer rescued exception
def dollar_restored(x)
  begin
    raise "a" if x
    "none"
  rescue => e
    begin
      raise NestInner, "b"
    rescue NestInner
      tmp = $!.message
    end
    "#{tmp} #{$!.message}"
  end
end

# a bare raise in the inner clause re-raises the inner exception to the outer rescue
def bare_inner(x)
  begin
    raise "a" if x
    "none"
  rescue
    begin
      raise NestInner, "b"
    rescue => f
      raise
    end
  end
rescue NestInner => g
  "got #{g.class} #{g.message}"
end

# the rescue modifier inside a clause
def modifier_in_clause(x)
  raise "a" if x
  "none"
rescue => e
  (raise NestInner, "m" rescue "mod #{$!.class} #{$!.message}")
end

# a rescue whose body holds a rescue (the inner region sits in the outer's body)
def body_inner(x)
  begin
    begin
      raise NestInner, "x" if x == 1
      raise NestOuter, "y" if x == 2
      "ok"
    rescue NestInner => e
      "inner #{e.message}"
    end
  rescue NestOuter => e
    "outer #{e.message}"
  end
end

# the same nesting in a block
def block_clause(xs)
  xs.map do |x|
    begin
      raise "a" if x == 1
      x
    rescue => e
      begin
        raise NestInner, "b"
      rescue NestInner => f
        "inner #{f.message} #{e.message}"
      end
    end
  end
end

def block_body(xs)
  xs.map do |x|
    begin
      begin
        raise NestInner, "x" if x == 1
        raise NestOuter, "y" if x == 2
        x
      rescue NestInner => e
        "inner #{e.message}"
      end
    rescue NestOuter => e
      "outer #{e.message}"
    end
  end
end

puts "clause inline 1: " + clause_inline(1)
puts "clause inline 2: " + clause_inline(2)
puts "clause inline 3: " + clause_inline(nil)
def clause_raise_caller(x)
  clause_inline_raise(x)
rescue NestInner => e
  "caller #{e.message} #{$!.message}"
end

puts "clause raise: " + clause_raise_caller(true)
puts "outer of clause: " + outer_of_clause(true)
puts "dollar restored: " + dollar_restored(true)
puts "bare inner: " + bare_inner(true)
puts "modifier: " + modifier_in_clause(true)
puts "body inner 0: " + body_inner(0).to_s
puts "body inner 1: " + body_inner(1).to_s
puts "body inner 2: " + body_inner(2).to_s
# a return from a block, out of a nested region, returns from the method (a pending return is held by each region)
def ret_from_block(xs)
  xs.each do |x|
    begin
      begin
        raise NestInner, "x" if x == 1
        return "returned #{x}" if x == 3
      rescue NestInner => e
        return "ret in clause #{e.message} #{$!.message}" if x == 1
      end
    rescue NestOuter
      "unused"
    end
  end
  "end"
end

# a break from a block, out of a nested region, ends the call with its value
def break_from_block(xs)
  r = xs.each do |x|
    begin
      begin
        raise NestInner, "x" if x == 2
      rescue NestInner
        break "broke #{$!.message}"
      end
    rescue NestOuter
      0
    end
  end
  r
end

# a bare raise in a clause of a rescue inside a block re-raises $! (the inner exception), caught by the block's own rescue
def bare_in_block(x)
  begin
    begin
      raise NestOuter, "outer" if x
      "none"
    rescue NestOuter
      [1].map do |y|
        begin
          begin
            raise NestInner, "inner"
          rescue NestInner
            raise
          end
        rescue NestInner => g
          "bare #{g.class} #{g.message}"
        end
      end
    end
  rescue NestOuter => h
    "unexpected"
  end
end

# a return from a method's loop, out of a nested clause, leaves $! as it was at the top
def loop_return
  out = []
  i = 0
  while i < 3
    i += 1
    begin
      raise NestInner, "w#{i}" if i % 2 == 1
      out << "ok#{i}"
    rescue NestInner => e
      begin
        raise NestOuter, "x" if i == 1
        out << "cont #{$!.message}"
        return out
      rescue NestOuter => f
        out << "brk #{$!.message}"
      end
    end
  end
  out
end

# a break out of a loop, out of nested clauses, leaves the loop at once
def while_break(n)
  i = 0
  out = []
  while true
    i += 1
    break if i > n
    begin
      begin
        raise NestInner, "i#{i}" if i % 2 == 1
        out << "ok#{i}"
      rescue NestInner => e
        begin
          raise NestOuter, "x" if i == 3
          out << "c #{e.message} #{$!.message}"
          break if i == 5
        rescue NestOuter => f
          out << "f #{$!.message}"
          break
        end
      end
    rescue NestOuter
      out << "bad"
    end
  end
  out
end

# a retry in a nested rescue re-runs its own body
def retry_nested(n)
  tries = 0
  begin
    begin
      tries += 1
      raise NestInner, "t#{tries}" if tries < n
      "done #{tries}"
    rescue NestInner
      retry
    end
  rescue NestOuter
    "outer"
  end
end

puts "block clause: " + block_clause([0, 1]).to_s
puts "block body: " + block_body([0, 1, 2]).to_s
puts "ret from block: " + ret_from_block([0, 1, 2, 3]).to_s
puts "ret from block 2: " + ret_from_block([5]).to_s
puts "break from block: " + break_from_block([1, 2, 3]).to_s
puts "bare in block: " + bare_in_block(true).to_s
puts "loop return: " + loop_return.to_s
puts "while break: " + while_break(7).to_s
puts "retry: " + retry_nested(3).to_s
puts "top: " + $!.nil?.to_s
0
