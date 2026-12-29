# CONST_ROM (const_rom_strings_kept, core_methods_changed): what a program may do to classes and still have its frozen
# literals' Strings static. Mixins, aliases, accessors and a block eval in the program's own classes, a method of a new
# name on String, a helper at the top level and a String's own `prepend` change no builtin, so KEPT, NAMES and UNITS are
# static objects. An object of the program compared with a constant's Strings by a builtin gets them as arguments: SORTED
# and ASKED are the heap's (Probe#<=> and Probe#=== change the String they are given). The const_rom_strings_core_*.rb
# programs each change a core class in one way, and none of their constants is static.
module Named
  def label
    "<#{name}>"
  end
end

class Item
  include Comparable
  include Named
  attr_accessor :name, :rank
  alias_method :title, :name

  def initialize(name, rank)
    @name = name
    @rank = rank
  end

  def <=>(other)
    rank <=> other.rank
  end
end
Item.class_eval do
  def twice
    rank * 2
  end
end

class String
  def blank_text?
    strip.empty?
  end
end

class Probe
  def <=>(other)
    other << "!" if other.is_a?(String)
    0
  end

  def ===(other)
    other << "?"
    true
  end
end

class Tbl
  KEPT = ["ab", "cd", "ef"].freeze
  NAMES = ["one", "two"].freeze
  UNITS = { x: "px", y: "em" }.freeze
  SORTED = ["s1", "s2"].freeze
  ASKED = ["a1", "a2"].freeze
end

def doubled(n)
  n * 2
end

out = []
buf = +"x"
buf.prepend("y")
out << buf
out << Tbl::KEPT.map(&:upcase) << Tbl::KEPT.sort.first.size << Tbl::KEPT.include?("cd") << doubled(Tbl::NAMES.max_by { |s| s.size }.size)
out << Tbl::NAMES.map { |n| Item.new(n.upcase, n.size) }.max.label << Item.new("t", 4).twice << Item.new("u", 1).title
out << "  ".blank_text? << Tbl::UNITS[:x].size << Tbl::UNITS.values.join(",") << (1..3).include?(2)
out << [Probe.new, Tbl::SORTED[0]].sort.size << Tbl::ASKED.any?(Probe.new)
[out, Tbl::KEPT, Tbl::NAMES, Tbl::UNITS, Tbl::SORTED, Tbl::ASKED]
