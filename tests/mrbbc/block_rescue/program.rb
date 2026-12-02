# Block-level rescue and ensure fixtures: a begin/rescue or begin/ensure inside a block's body. Each method runs a block that
# completes, raises, returns or breaks, with the clause appending to $log, so each result shows which clause ran. The test
# runs each one under CRuby and through mrbbc.
class BlockFixtureError < StandardError
end

$log = ""

module Blk
  # a rescued error inside a block: the rescue takes it, and the block goes on with the next element
  def self.rescued_in_block(raw)
    out = ""
    [raw.to_s, "err"].each do |s|
      begin
        raise BlockFixtureError, "boom" if s == "err"
        out = out + "ok:" + s + ";"
      rescue BlockFixtureError => e
        out = out + "rescued:" + e.message + ";"
      end
    end
    out
  end

  # an ensure in a block: the clause runs on a normal exit and on an error, which then escapes the block
  def self.ensure_in_block(raw)
    res = "none"
    [1].each do |x|
      begin
        raise BlockFixtureError, "boom" if raw == "err"
        res = "body" + x.to_s
      ensure
        $log = $log + "e"
      end
    end
    res
  end

  # a block that returns normally after a rescue: the block's value is not used, the method goes on
  def self.returns_after_rescue(raw)
    res = "none"
    [raw.to_s].each do |v|
      begin
        raise BlockFixtureError, "bad" if v == "err"
        res = v + "!"
      rescue BlockFixtureError
        res = "fallback"
      end
    end
    "after:" + res
  end

  # the error of a block's ensure (the block raises) caught by the method that called it
  def self.caught(raw)
    ensure_in_block(raw)
  rescue BlockFixtureError => e
    "caught:" + e.message
  end

  # a return out of a block with a rescue: the return leaves the method, and the rescue returns from the method too
  def self.return_in_block(raw)
    [1, 2].each do |x|
      begin
        raise BlockFixtureError, "x" if raw == "err"
        return "early" + x.to_s if raw == "ret"
      rescue BlockFixtureError
        return "resc"
      end
    end
    "done"
  end

  # a return out of a block through its ensure: the clause runs, and the method returns the value
  def self.return_through_ensure(raw)
    [1].each do |x|
      begin
        raise BlockFixtureError, "x" if raw == "err"
        return "r" + raw.to_s if raw == "ret"
        $log = $log + "b"
      ensure
        $log = $log + "f"
      end
    end
    "n"
  end

  # a return from a block inside another block whose ensure the return passes through
  def self.nested_return(raw)
    [1].each do |x|
      begin
        [2].each { |y| return "inner" + y.to_s if raw == "ret" }
        $log = $log + "g"
      ensure
        $log = $log + "h"
      end
    end
    "fell"
  end

  # a break out of a block with an ensure: the call the block was passed to returns the value
  def self.break_ensure(raw)
    res = [1, 2].each do |x|
      begin
        break "brk" if raw == "brk"
        $log = $log + "k"
      ensure
        $log = $log + "l"
      end
    end
    res.to_s
  end

  # a break out of a block with a rescue (no ensure): the call the block was passed to returns the value
  def self.break_rescue(raw)
    res = [1, 2].each do |x|
      begin
        raise BlockFixtureError, "x" if raw == "err"
        break "brk" if raw == "brk"
      rescue BlockFixtureError
        break "resc"
      end
    end
    res.to_s
  end

  # a return from a block inside another block with a rescue (no ensure): the return passes through the outer block
  def self.nested_return_rescue(raw)
    [1].each do |x|
      begin
        [2].each { |y| return "inner" + y.to_s if raw == "ret" }
      rescue BlockFixtureError
        $log = $log + "r"
      end
    end
    "fell"
  end

  # a clause that raises while a return is pending: the error replaces the return (the body's return is dropped)
  def self.raise_in_clause(raw)
    [1].each do |x|
      begin
        return "body" if raw == "ret"
        $log = $log + "b"
      ensure
        $log = $log + "c"
        raise BlockFixtureError, "clause" if raw == "ret"
      end
    end
    "n"
  end

  # a return in the clause overrides the body's pending return
  def self.clause_return_overrides(raw)
    [1].each do |x|
      begin
        return "body" if raw == "ret"
      ensure
        return "clause" if raw == "ret"
        $log = $log + "d"
      end
    end
    "n"
  end

  # a rescue in a block that raises again: the error leaves the block
  def self.reraise_in_block(raw)
    [1].each do |x|
      begin
        raise BlockFixtureError, "inner" if raw == "err"
      rescue BlockFixtureError => e
        raise BlockFixtureError, "again:" + e.message
      end
    end
    "ok"
  end
end
