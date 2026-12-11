# The program side of the API batch test (apinext.c, whose Init_apinext runs before this). Each ApiNext method calls one
# of the layer's new functions; the output of each line must match CRuby's.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end

class Probe
  def initialize
    @x = 7
  end

  def call_me(a)
    a * 2
  end
end

show('range 1..3 of 5') { ApiNext.range_beg_len(1..3, 5, 0) }
show('range 1...-1 of 5') { ApiNext.range_beg_len(1...-1, 5, 0) }
show('range -2.. of 5') { ApiNext.range_beg_len(-2.., 5, 0) }
show('range ..2 of 5') { ApiNext.range_beg_len(..2, 5, 0) }
show('range 2..10 of 5, clamped') { ApiNext.range_beg_len(2..10, 5, 0) }
show('range 2..10 of 5, err 1') { ApiNext.range_beg_len(2..10, 5, 1) }
show('range 7..9 of 5, err 0') { ApiNext.range_beg_len(7..9, 5, 0) }
show('range 7..9 of 5, err 1') { ApiNext.range_beg_len(7..9, 5, 1) }
show('range -9..1 of 5, err 0') { ApiNext.range_beg_len(-9..1, 5, 0) }
show('not a range') { ApiNext.range_beg_len(3, 5, 0) }

show('synchronize') { ApiNext.synchronize(Thread::Mutex.new) { 42 } }
show('synchronize raises') do
  m = Thread::Mutex.new
  ApiNext.synchronize(m) { raise ArgumentError, 'inside' }
end
show('synchronize after a raise') { ApiNext.synchronize(Thread::Mutex.new) { :again } }

show('check_funcall present') { ApiNext.check_funcall(Probe.new, :call_me, 4) }
show('check_funcall absent') { ApiNext.check_funcall(Probe.new, :nope, 4) }

show('succ') { ApiNext.succ('az') }
show('format') { ApiNext.format('%05.1f|%s', 3.14159, 'x') }
show('format no args') { ApiNext.format('plain') }
show('format empty') { ApiNext.format }

show('module') do
  m = ApiNext.module
  [m.class, m.is_a?(Module)]
end

show('arity proc') { ApiNext.arity(proc { |a, b| a }) }
show('arity lambda *') { ApiNext.arity(lambda { |*a| a }) }
show('arity empty proc') { ApiNext.arity(proc { }) }
show('arity lambda opt') { ApiNext.arity(->(a, b = 1) { a }) }
