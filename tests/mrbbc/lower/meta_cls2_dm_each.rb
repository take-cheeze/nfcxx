class C; [:p, :q].each { |n| define_method(n) { n } }; end
C.new.q
