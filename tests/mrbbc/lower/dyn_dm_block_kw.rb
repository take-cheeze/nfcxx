class C
  %i[save destroy].each do |n|
    define_singleton_method("before_#{n}") { |*a, **o, &b| b ? [n, a, o.to_a, b.call(1)] : [n, a, o.to_a] }
  end
end
args = [7, 8]
blk = proc { |x| x * 5 }
[C.before_save(1, 2, if: 3) { |x| x + 1 }, C.before_destroy(*args), C.before_destroy(&blk).last]
