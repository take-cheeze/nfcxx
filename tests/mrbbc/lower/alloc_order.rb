# ALLOC_ORDER (run.sh): a class reopened in a second body of its module, each body with an accessor. The two class bodies
# are children of two ireps, so they were in two heap blocks, and the layout of Box's instance variables took the
# accessors in the order of the blocks' addresses: the IR depended on the allocator. The suite lowers every program
# under a second malloc (alloc_reverse.c) and compares.
module AllocOrder
  class Box
    attr_accessor :first
  end
end
module AllocOrder
  class Box
    attr_accessor :second
  end
end
b = AllocOrder::Box.new
b.second = 2
b.first = 1
b.first * 10 + b.second
