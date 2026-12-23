# --compact (compact_sends.flags): a send is one runtime call (mrbbc_send_ic), which must do what the site's own branches do:
# the lookup again after a redefinition, a singleton method, an alias, the visibility checks, method_missing and its
# arguments, a builtin for the receivers the program's method is not for, a block's break and next, and keyword arguments.
$log = []

class Plain
  attr_accessor :size
  def initialize(size) = @size = size
  def go(a, b = 2, *rest) = [a, b, rest]
  def key(a, k: 1, z: 2) = [a, k, z]
  def self_call(x) = hidden(x) + 1
  def each_twice
    yield 1
    yield 2
    :done
  end
  def pass(&blk) = each_twice(&blk)
  protected def guarded = :guarded
  def ask(o) = o.guarded
  private

  def hidden(x) = x * 10
end

class Ghost
  def method_missing(name, *args, &blk)
    return [name, args, blk ? blk.call(3) : nil] if name.to_s.start_with?("g")
    super
  end
  def respond_to_missing?(name, all = false) = name.to_s.start_with?("g")
  def through = ghost_self(7)
end

def try
  yield
rescue NoMethodError, ArgumentError => e
  e.class
end

def find_break(p)
  p.each_twice { |x| break x * 100 if x == 2 }
end

def early(p)
  p.pass { |x| return [:early, x] if x == 2 }
  :late
end

pl = Plain.new(5)
gh = Ghost.new
$log << pl.go(1) << pl.go(1, 3) << pl.go(1, 3, 4, 5) << pl.key(1) << pl.key(1, k: 5, z: 6)
$log << pl.self_call(4) << [pl, [1, 2, 3], "four"].map { |o| o.size }
$log << find_break(pl) << early(pl) << pl.pass { |x| next x }
$log << try { pl.hidden(1) } << try { pl.guarded } << pl.ask(Plain.new(1)) << try { pl.go } << try { pl.nothing(1) }
$log << gh.ghost(1, 2) << gh.go(9) { |x| x + 1 } << gh.through << try { gh.other }

# the sites below see one class first, then another, then the same class changed
def site(o) = o.go(0)
2.times { $log << site(pl) }
$log << site(gh)
class Plain
  alias old_go go
  def go(a) = [:new, a]
end
$log << site(pl) << pl.old_go(8)
def pl.go(a) = [:own, a]
$log << site(pl) << site(Plain.new(2))
class Plain
  undef_method :go
end
$log << try { site(Plain.new(3)) }
$log
