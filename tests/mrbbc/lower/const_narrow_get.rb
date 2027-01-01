# CONST_NARROW: const_get only reads the constant tables, so a program that calls it keeps its closed constants (--no-const-narrow
# switches them off, as does a const_set or remove_const of a computed name).
TOP = 5
module Opts
  LIMIT = 3
  MODE = "fast".freeze
  class Item
    SIZE = 2
    def size = SIZE + LIMIT + TOP
  end
  HIDDEN = 9
  private_constant :HIDDEN
  def self.hidden = HIDDEN
end
n = "Opts::Item"
names = [:LIMIT, "MODE"]
[Object.const_get(n) == Opts::Item, Object.const_get(n).new.size, names.map { |s| Opts.const_get(s) }, Opts.const_get(:HIDDEN),
 Opts.__send__(:const_get, :LIMIT, false), Object.const_get("Opts::Item::SIZE"), Opts.hidden, TOP, Opts::LIMIT, Opts::MODE == "fast",
 Opts::Item.new.is_a?(Opts::Item)]
