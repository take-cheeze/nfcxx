# frozen_string_literal: true

# One string of several methods whose order is not the recorded one (ActiveSupport's delegate of public_instance_methods). Given an
# argument, one of the methods is not a recorded one: none of them is defined.
class Parts; end

if ARGV[0]
  begin
    Parts.class_eval('def three; 3; end;def four; 4; end')
  rescue NotImplementedError => e
    p e.class
  end
  p Parts.method_defined?(:three)
else
  Parts.class_eval(['def three; 3; end', 'def one(...); :one; end'].join(';'))
  p Parts.new.three, Parts.new.one(1, 2), Parts.method_defined?(:two)
  p Parts.class_eval('def two(a); [:two, a]; end;def three; 3; end')
  p Parts.new.two(5)
end
