class C; attr_reader *%i[a b]; end
o = C.new
o.respond_to?(:a) && o.respond_to?(:b)
