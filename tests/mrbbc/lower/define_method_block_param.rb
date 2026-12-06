# A block parameter (&blk) of a define_method body takes the block the defined method's call gave (nil without one), as
# CRuby's does; it may be called, passed on or kept. Lib/scheduler/defer.rb's capture_later defines `later` with
# `|*, **, &blk|` on self and keeps the blocks. A block of a block in the body sees none of its own.
class Wrap
  define_method(:run) { |a, &blk| blk ? blk.call(a) : :none }
  define_method(:fwd) { |a, &blk| [a, a + 1].map(&blk) }
  define_method(:keep) { |&blk| @kept = blk; :kept }
  define_method(:inner) { |&blk| [1].map { |x| blk.call(x) } }
  def call_kept(v) = @kept.call(v)
  def capture_later
    captured = []
    define_singleton_method(:later) { |*, **, &blk| captured << blk }
    yield
    captured.shift.call until captured.empty?
    captured
  end
end
w = Wrap.new
out = []
w.capture_later { w.later(1, k: 2) { out << :first }; w.later { out << :second }; out << :during }
lam = lambda { |x| x * 3 }
r = [w.run(1) { |x| x + 10 }, w.run(2), w.fwd(3) { |x| x * 2 }, w.fwd(4, &lam), w.keep { |x| x - 1 }, w.call_kept(9)]
r << w.inner { |x| x + 0.5 } << out
r
