class C; [:p, :q].each { |n| define_method(n) { n } }; def t = q; end
C.new.t
