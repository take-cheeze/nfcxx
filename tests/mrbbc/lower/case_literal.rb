# case/when of literals (CASE_LIT) and x == :name (SYM_EQ) with core's == and ===: the tests are made in place, and the
# subjects they do not decide (a Float, a Bignum, an object with its own ==) go through ===. The classes here define == on
# their own instances only.
class EqAny
  def ==(other)
    true
  end
end

class Node
  attr_reader :name

  def initialize(name)
    @name = name
  end

  def ==(other)
    other.is_a?(Node) && name == other.name
  end
end

class Text < String
end

def sym(v)
  case v
  when :let then 1
  when :store, :load then 2
  when :"two words" then 3
  end
end

def word(v)
  case v
  when nil then :nil
  when true then :true
  when false then :false
  else :other
  end
end

def int(v)
  case v
  when 0 then :zero
  when -1, -300 then :neg
  when 70_000 then :big
  when 3 then :three
  else :none
  end
end

def str(v)
  case v
  when "" then :empty
  when "let", "load" then :word
  when "a\0b" then :nul
  else :none
  end
end

def mixed(v)
  case v
  when :a then 1
  when "a" then 2
  when 1 then 3
  when nil then 4
  when Array then 5
  when 1.5 then 6
  when Range then 7
  else 8
  end
end

def is_load(v) = v == :load ? 1 : 0

def kept(v)
  hit = :let === v
  text = "let" === v
  [hit, text, (:let === v) && v, ("let" === v) || v]
end

def nested(v)
  begin
    case v
    when :let then raise "let"
    when "x" then raise "x"
    end
    :none
  rescue => e
    case e.message
    when "let" then :rescued_let
    when "x" then :rescued_x
    end
  end
end

vals = [:let, :store, :load, :"two words", :a, nil, true, false, 0, -1, -300, 70_000, 3, 1, 1.0, 3.0, 0.0, 1.5, 1 << 70,
        1 << 62, "", "let", "load", "loaf", "a\0b", "a", "x", Text.new("let"), [], {}, EqAny.new, Node.new("let"), Array, 1..2]
def all(vals)
  maps = [vals.map { |v| sym(v) }, vals.map { |v| word(v) }, vals.map { |v| int(v) }, vals.map { |v| str(v) },
          vals.map { |v| mixed(v) }, vals.map { |v| is_load(v) }]
  maps + [kept(:let), kept("let"), kept(1), nested(:let), nested("x"), nested(2), "let".to_sym == :let, sym(("lo" + "ad").to_sym)]
end

all(vals)
