# Object#<=>, and sort, min, max and sort_by of values that have no other order
p nil <=> nil, nil <=> 1, true <=> true, true <=> false, Object.new <=> 1, (:a.to_proc <=> 1)
p [nil, nil].sort, [nil, nil].min, [nil].max, [[1, nil], [1, nil]].sort
begin; [nil, 1].sort; rescue => e; p e.class, e.message; end
begin; [nil, 1].min; rescue => e; p e.class, e.message; end
begin; [1, nil].sort_by { _1 }; rescue => e; p e.class; end
o = Object.new; p [o, o].sort.size, [true, true].sort
p [3, 2, 3].sort_by { nil }.sort, [3, 2].min_by { nil }, [3, 2].max_by { nil }
def a(x) = x.min { |a, b| b <=> a }
def b(x) = x.max { |a, b| b <=> a }
p [1, 3].min { |a, b| b <=> a }, a([1, 3]), b([1, 3]), a([1, 3].each), a({ 1 => 2, 3 => 4 }), a(1..3)
p [1, 3, 2].min(2) { |a, b| b <=> a }, [1, 3, 2].max(2) { |a, b| b <=> a }
