class Model
  %w[name age].each do |f|
    class_eval "def #{f}; @#{f}; end; def #{f}=(v); @#{f} = v; end", __FILE__, __LINE__
  end
  class_eval("def label = \"\#{name}:\#{age}\"")
end
m = Model.new
m.name = "ann"
m.age = 7
puts m.name, m.age, m.label
p Model.instance_methods(false).sort
