class C; %i[a b].each { |m| send(:define_method, "#{m}_x") { m } }; end
C.new.b_x
