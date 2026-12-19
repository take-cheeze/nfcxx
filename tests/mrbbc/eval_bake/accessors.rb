# Boot code that evaluates strings (class_eval of generated accessors), then an entry method. The boot prints a line; with the
# world image of the boot taken at build time, the program starts at `run` without running it.
puts "boot"
class Model
  %w[name age].each do |f|
    class_eval "def #{f}; @#{f}; end; def #{f}=(v); @#{f} = v; end", __FILE__, __LINE__
  end
  class_eval("def label = \"\#{name}:\#{age}\"")
  Model2 = Class.new { class_eval "def kind = :anon" }
end

def run
  m = Model.new
  m.name = "ann"
  m.age = 7
  puts m.name, m.age, m.label, Model::Model2.new.kind
  p Model.instance_methods(false).sort
end

run
