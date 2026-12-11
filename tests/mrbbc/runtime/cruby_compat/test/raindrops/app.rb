# raindrops' C extension (the core Raindrops class: counters in anonymous shared memory), unmodified, under CRuby and lowered.
# Its Ruby part (lib/raindrops.rb) only adds the keyword-argument #initialize; the program defines that part here.
# The Linux-only Init (inet_diag and tcp_info) is not built: see gems.txt.
class Raindrops
  def initialize(size, io: nil, zero: false)
    initialize_cimpl(size, io, zero)
  end
end

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

r = Raindrops.new(4)
show('initial') { r.to_ary }
show('size') { r.size }
show('capa is a page multiple') { r.capa % Raindrops::PAGE_SIZE == 0 }
r.incr(0)
r.incr(0, 5)
r.incr(2, 3)
show('incr/decr') { r.decr(2); r.to_ary }
show('aref') { [r[0], r[1], r[3]] }
show('aset') { r[1] = 7; r.to_ary }
show('shrink') { r.size = 2; [r.size, r.to_ary] }
show('grow past capa') { r.size = 100000 }
show('after failed grow') { [r.size, r[0]] }
copy = r.dup
show('dup snapshot') { copy.to_ary }
r.incr(0)
show('dup independent') { [copy[0], r[0]] }
show('to_io') { r.to_io }
show('PAGE_SIZE class') { Raindrops::PAGE_SIZE.class }
show('SIZE') { Raindrops::SIZE.class }
show('MAX') { Raindrops::MAX.class }
show('size < 1') { Raindrops.new(0) }
show('re-initialize') { r.send(:initialize_cimpl, 3, nil, false) }
show('out of range aref') { r[99999999] }
r.evaporate!
show('evaporated') { r[0] }
show('evaporated size') { r.size }

# the collector frees mapped regions of unreachable Raindrops objects (every allocation with MRBBC_GC_THRESHOLD=1)
total = 0
60.times do |i|
  rd = Raindrops.new(2)
  rd.incr(1, i)
  total += rd[1]
end
puts "gc loop total: #{total}"
