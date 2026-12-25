# The strings of Active Support's CodeGenerator for a model's attributes (scripts/mrbbc-eval-units.rb's TEMPLATES): the methods are made in
# a cache module and copied to the model's. Given an argument, a string that is none of them.
class Model
  def initialize = @attributes = { "title" => "first", "odd" => 1 }

  def _read_attribute(name) = @attributes.fetch(name) { yield name }
  def _write_attribute(name, value) = @attributes[name] = value

  private

  def missing_attribute(name, stack) = raise(KeyError, "missing #{name} #{stack.is_a?(Array)}")
  def attribute_was(name) = "#{name} was"
  def attribute?(name) = @attributes.key?(name)
  def attribute_change(name, *args, deep: false, &block) = [name, args, deep, block&.call]
  def attribute_default=(name, value)
    @attributes["#{name}_default"] = value
  end
  def attribute_changed?(name, from: :any, to: :any) = [name, from, to]
  def heading_was = "heading"
end

CACHE = Module.new
def generate(*sources) = CACHE.module_eval("# frozen_string_literal: true\n" + sources.join(";"), "attributes.rb", 1)
def reader(name) = ["def #{name}", "  _read_attribute('#{name}') { |n| missing_attribute(n, caller) }", "end"]
def writer(name) = ["def #{name}=(value)", "  _write_attribute('#{name}', value)", "end"]

generate(*reader("title"), *writer("title"), *writer("odd"), *reader("gone"))
generate("def title_was()", 'self.attribute_was("title")', "end", "def odd?()", 'self.attribute?("odd")', "end",
         "def title_change(...)", 'self.attribute_change("title", ...)', "end",
         "def title_changed?(**options)", 'self.attribute_changed?("title", **options)', "end",
         "def title_default=(value)", %q[send(:'attribute_default=', "title", value)], "end",
         "def old_title_was()", "self.heading_was()", "end")
%i[title title= odd= gone title_was odd? title_change title_changed? title_default= old_title_was].each do |name|
  Model.define_method(name, CACHE.instance_method(name))
end
Model.define_method(:heading=, CACHE.instance_method(:title=))

m = Model.new
p m.title, (m.title = "second"), m.title, (m.heading = "third"), m.title
begin
  m.gone
rescue KeyError => e
  p e.message
end
p m.title_was, m.odd?, m.old_title_was
p m.title_changed?, m.title_changed?(to: 1)
p m.title_change, m.title_change(1, 2, deep: true) { 3 }
m.title_default = 4
p m._read_attribute("title_default") { nil }
begin
  m.title_was(1)
rescue ArgumentError => e
  p e.message
end

begin
  generate(*reader("late"), "def later", "  1 + 1", "end") if ARGV[0]
rescue NotImplementedError
  puts "refused"
end
