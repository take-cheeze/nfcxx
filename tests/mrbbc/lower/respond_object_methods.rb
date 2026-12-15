class A; end
a = A.new
[a.respond_to?(:to_s), a.respond_to?(:puts), a.respond_to?(:puts, true), 1.respond_to?(:inspect)]
