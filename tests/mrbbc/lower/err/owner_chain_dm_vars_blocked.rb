class Base
  [:foo, :new].each do |m|
    define_method(m) { 1 }
  end
end

class Child < Base
  def make
    new
  end
end

Child.new.make
