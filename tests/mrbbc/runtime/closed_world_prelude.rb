# frozen_string_literal: true

# The closed world's Ruby prelude: the methods of CRuby's core that a closed program (every source compiled in) answers in
# Ruby. It is compiled FIRST (scripts/mrbbc-gem-sources.rb puts it at the head of the source list; --no-prelude leaves it
# out), so a program's own method of the same name can `super` into it (the lowering's native handling of these names does
# not give `super` a method to reach), and so a builtin that is only ever a Ruby one-liner need not be written in C.
# CRuby itself must NOT load this file: its own core has the real methods (scripts/mrbbc-eval-units.rb discover without
# --interp skips it).

# A UTF-8 String counts its characters (length, [], index, inspect, upcase, ...), as CRuby's does; without the prelude the
# runtime's Strings count bytes, as the pinned mruby's do (mrbrt.c, utf8_strings).
__utf8_strings

# The text the runtime reads is UTF-8 and is never transcoded: a program may restate that (rails.rb sets both), nothing else.
class Encoding
  def self.default_external = UTF_8

  def self.default_internal = @default_internal

  def self.default_external=(encoding)
    raise ArgumentError, "default external can not be nil" if encoding.nil?

    __only_utf8(encoding)
  end

  def self.default_internal=(encoding)
    __only_utf8(encoding) unless encoding.nil?
    @default_internal = encoding.nil? ? nil : UTF_8
  end

  def self.__only_utf8(encoding)
    return if encoding.to_s.casecmp?("utf-8")

    raise NotImplementedError, "a default encoding other than UTF-8 is not supported"
  end

  # (UTF-16 and UTF-32 without a byte order, and the stateful ones: none is an encoding of the runtime's strings)
  def dummy? = %w[UTF-16 UTF-32 UTF-7 ISO-2022-JP ISO-2022-JP-2 ISO-2022-JP-KDDI CP50220 CP50221 IBM037].include?(to_s)
end

# A binding has no variables to read here (compiled code keeps no names of its locals): it knows its receiver, and is a value to pass on, as
# ERB#result passes TOPLEVEL_BINDING to eval, whose compiled strings depend on no binding (eval_unit_scope.rb).
class Binding
  attr_reader :receiver

  def __of(receiver)
    @receiver = receiver
    self
  end

  def local_variable_get(name) = raise(NotImplementedError, "a closed world keeps no local variables of a binding (#{name})")
  def local_variable_set(name, _value) = local_variable_get(name)
  def local_variable_defined?(name) = local_variable_get(name)
  def local_variables = local_variable_get("local_variables")
end

module Kernel
  def binding = Binding.allocate.__of(self)
  private :binding
end

TOPLEVEL_BINDING = Binding.allocate.__of(self) unless defined?(TOPLEVEL_BINDING)

# {path => lambda} of the files that run when the program requires them, not at their place in the source list (mrbc_rb's FILE#D)
MRBBC_DEFERRED_FILES = {}

# {feature => path} of those that a require may name below the load path (scripts/discourse-world-sources.rb --waiting)
MRBBC_DEFERRED_FEATURES = {}

module Kernel
  # the path of an autoload when its file waits, or it is a directory
  def self.__deferred_path(path)
    return if MRBBC_DEFERRED_FILES.empty?

    path = path.to_s
    file = path.start_with?("/") ? path : MRBBC_DEFERRED_FEATURES.fetch(path.delete_suffix(".rb"), path)
    return path if MRBBC_DEFERRED_FILES.key?(file) || MRBBC_DEFERRED_FILES.key?("#{file}.rb")

    path if path.start_with?("/") && !path.end_with?(".rb") && File.directory?(path)
  end

  # load of a file of the program that waits (a Rails initializer, config/routes.rb): it runs at each load
  def load(path, _wrap = false)
    body = MRBBC_DEFERRED_FILES[File.expand_path(path)]
    raise LoadError, "cannot load such file -- #{path}" unless body

    (body.is_a?(Array) ? body[0] : body).call
    true
  end
  private :load
end

MRBBC_REFINED = [] # the names that refinements gave to classes

module Kernel
  def using(refinements)
    raise TypeError, "wrong argument type #{refinements.class} (expected Module)" unless refinements.instance_of?(Module)

    refinements.__use_refinements
    self
  end
  private :using
end

class Module
  # (where a constant was set is not kept: [], as for one that C code set)
  def const_source_location(name, inherit = true) = const_defined?(name, inherit) ? [] : nil

  # Refinements. The methods of `refine` wait for a `using`, which gives them to the class itself: a closed program that uses them sees
  # them in all of its files, not only in the one of the `using`. One that would replace a method the class has is refused, since the other
  # files must go on calling that one. A module whose `using` never runs (a backport for an older Ruby) changes nothing.
  def refine(target, &block)
    raise ArgumentError, "no block given" unless block

    (@__refinements ||= []) << [target, block]
    target
  end

  def __use_refinements
    (@__refinements || []).each do |target, block|
      methods = Module.new
      methods.class_exec(&block)
      names = methods.instance_methods(false)
      known = names.find { |name| target.method_defined?(name) && !MRBBC_REFINED.include?(name) }
      raise NotImplementedError, "a refinement of #{target}##{known}, which the class has, is not supported" if known

      MRBBC_REFINED.concat(names)
      target.include(methods)
    end
    @__refinements = nil
  end

  # Every source is compiled in. The constant's file waits when it is a deferred one (MRBBC_DEFERRED_FILES), or a directory (Zeitwerk's
  # namespaces): the first use of the constant requires it. Any other file has run, and the name is only kept for a private_constant of
  # it. ActiveSupport::Autoload#autoload calls `super` into this one.
  def autoload(name, path) = __autoload_note(name, Kernel.__deferred_path(path))

  def autoload?(name, inherit = true)
    found = __autoload_path(name)
    return found if found || !inherit || !is_a?(Class)

    superclass&.autoload?(name)
  end
end

class Object
  # Kernel#autoload (a plain `autoload :A, 'a'` at the top level or in a method) is private
  private def autoload(name, path) = Object.__autoload_note(name, Kernel.__deferred_path(path))

  private def autoload?(name, _inherit = true) = Object.__autoload_path(name)
end

# The core methods the runtime has no builtin for. A builtin of the same name on another class still answers its receivers:
# the lookup finds these on the class that has them only.
module Enumerable
  # how many of the values match the pattern (or the block, or are true), no more than limit
  def self.__matches(values, pattern, block, limit)
    found = 0
    values.each do |value|
      hit = pattern.empty? ? (block ? block.call(value) : value) : pattern[0] === value
      next unless hit

      found += 1
      return found if found == limit
    end
    found
  end

  # the Enumerable of a program's class: over its each. What an endless each may be asked for stops as soon as it can
  def to_a(*args, **options)
    values = []
    if options.empty?
      each(*args) { |*value| values << (value.size > 1 ? value : value[0]) }
    else
      each(*args, **options) { |*value| values << (value.size > 1 ? value : value[0]) }
    end
    values
  end

  def entries(*args) = to_a(*args)

  def each_entry(*args, &block)
    return to_enum(:each_entry, *args) unless block

    each(*args) { |*value| block.call(value.size > 1 ? value : value[0]) }
    self
  end

  def first(count = (single = true; 1))
    raise ArgumentError, "attempt to take negative size" if count < 0

    values = []
    return values if count == 0

    each do |*value|
      values << (value.size > 1 ? value : value[0])
      break if values.size == count
    end
    single ? values[0] : values
  end

  def take(count) = first(count)

  def find(if_none = nil, &block)
    return if_none ? to_enum(:find, if_none) : to_enum(:find) unless block

    each_entry { |value| return value if block.call(value) }
    if_none&.call
  end

  def detect(if_none = nil, &block)
    return if_none ? to_enum(:detect, if_none) : to_enum(:detect) unless block

    find(if_none, &block)
  end

  def chain(*others) = Enumerator::Chain.new(self, *others)

  def find_index(*target, &block)
    return to_enum(:find_index) if target.empty? && !block

    index = 0
    each_entry do |value|
      return index if target.empty? ? block.call(value) : value == target[0]

      index += 1
    end
    nil
  end

  def include?(target)
    each_entry { |value| return true if value == target }
    false
  end

  def member?(target) = include?(target)

  def take_while(&block)
    return to_enum(:take_while) unless block

    values = []
    each_entry do |value|
      return values unless block.call(value)

      values << value
    end
    values
  end

  def any?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 1

  def none?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 0

  def one?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 2) == 1

  def all?(*pattern, &block)
    each_entry do |value|
      return false unless pattern.empty? ? (block ? block.call(value) : value) : pattern[0] === value
    end
    true
  end

  def each_with_index(*args, &block)
    return to_enum(:each_with_index, *args) unless block

    index = -1
    each(*args) { |*value| block.call(value.size > 1 ? value : value[0], index += 1) }
    self
  end

  def each_with_object(memo, &block)
    return to_enum(:each_with_object, memo) unless block

    each_entry { |value| block.call(value, memo) }
    memo
  end

  def each_slice(size, &block)
    return to_enum(:each_slice, size) unless block
    raise ArgumentError, "invalid slice size" if size <= 0

    slice = []
    each_entry do |value|
      slice << value
      next if slice.size < size

      full = slice
      slice = []
      block.call(full)
    end
    block.call(slice) unless slice.empty?
    self
  end

  def each_cons(size, &block)
    return to_enum(:each_cons, size) unless block
    raise ArgumentError, "invalid size" if size <= 0

    window = []
    each_entry do |value|
      window.shift if window.size == size
      window << value
      block.call(window.dup) if window.size == size
    end
    self
  end

  def cycle(count = nil, &block)
    return count ? to_enum(:cycle, count) : to_enum(:cycle) unless block

    to_a.cycle(count, &block)
  end

  def zip(*others, &block)
    lists = others.map(&:to_a)
    index = -1
    rows = to_a.map { |value| [value, *lists.map { |list| list[index + 1] }].tap { index += 1 } }
    return rows unless block

    rows.each(&block)
    nil
  end

  def reverse_each(&block)
    return to_enum(:reverse_each) unless block

    to_a.reverse_each(&block)
    self
  end

  def inject(*args, &block)
    values = to_a
    case args.size
    when 0 then values.inject(&block)
    when 1
      if block then values.inject(args[0], &block)
      else
        operator = args[0]
        memo = values[0]
        values.drop(1).each { |value| memo = memo.__send__(operator, value) }
        memo
      end
    else
      memo = args[0]
      values.each { |value| memo = memo.__send__(args[1], value) }
      memo
    end
  end

  def reduce(*args, &block) = inject(*args, &block)

  def count(*target, &block)
    found = 0
    each_entry { |value| found += 1 if target.empty? ? (block ? block.call(value) : true) : value == target[0] }
    found
  end

  def to_h(*args, &block) = block ? to_a(*args).to_h(&block) : to_a(*args).to_h

  def to_set(&block) = block ? Set.new(to_a, &block) : Set.new(to_a)

  def min(count = nil, &block) = Enumerable.__extreme(to_a, count, block, false)

  def max(count = nil, &block) = Enumerable.__extreme(to_a, count, block, true)

  def self.__extreme(values, count, block, largest)
    if count
      sorted = block ? values.sort(&block) : values.sort
      sorted = sorted.reverse if largest
      sorted.first(count)
    elsif largest then block ? values.max(&block) : values.max
    else block ? values.min(&block) : values.min
    end
  end

  def minmax(&block) = [min(&block), max(&block)]

  def sort(&block) = block ? to_a.sort(&block) : to_a.sort

  def sum(start = 0, &block) = block ? to_a.sum(start, &block) : to_a.sum(start)

  def uniq(&block) = block ? to_a.uniq(&block) : to_a.uniq

  def drop(count) = to_a.drop(count)

  def compact = to_a.compact

  def tally(*into) = into.empty? ? to_a.tally : to_a.tally(into[0])

  def grep(pattern, &block) = block ? to_a.grep(pattern, &block) : to_a.grep(pattern)

  def grep_v(pattern, &block) = block ? to_a.grep_v(pattern, &block) : to_a.grep_v(pattern)

  def map(&block) = block ? to_a.map(&block) : to_enum(:map)

  def collect(&block) = block ? to_a.map(&block) : to_enum(:collect)

  def flat_map(&block) = block ? to_a.flat_map(&block) : to_enum(:flat_map)

  def collect_concat(&block) = block ? to_a.flat_map(&block) : to_enum(:collect_concat)

  def select(&block) = block ? to_a.select(&block) : to_enum(:select)

  def filter(&block) = block ? to_a.select(&block) : to_enum(:filter)

  def find_all(&block) = block ? to_a.select(&block) : to_enum(:find_all)

  def filter_map(&block) = block ? to_a.filter_map(&block) : to_enum(:filter_map)

  def reject(&block) = block ? to_a.reject(&block) : to_enum(:reject)

  def partition(&block) = block ? to_a.partition(&block) : to_enum(:partition)

  def group_by(&block) = block ? to_a.group_by(&block) : to_enum(:group_by)

  def sort_by(&block) = block ? to_a.sort_by(&block) : to_enum(:sort_by)

  def min_by(count = nil, &block)
    return count ? to_enum(:min_by, count) : to_enum(:min_by) unless block

    count ? to_a.min_by(count, &block) : to_a.min_by(&block)
  end

  def max_by(count = nil, &block)
    return count ? to_enum(:max_by, count) : to_enum(:max_by) unless block

    count ? to_a.max_by(count, &block) : to_a.max_by(&block)
  end

  def minmax_by(&block) = block ? to_a.minmax_by(&block) : to_enum(:minmax_by)

  def drop_while(&block) = block ? to_a.drop_while(&block) : to_enum(:drop_while)

  def chunk(&block) = block ? to_a.chunk(&block) : to_enum(:chunk)

  def chunk_while(&block) = to_a.chunk_while(&block)

  def slice_before(*pattern, &block)
    test = pattern.empty? ? block : ->(value) { pattern[0] === value }
    to_a.slice_when { |_, value| test.call(value) }
  end

  def slice_after(*pattern, &block)
    test = pattern.empty? ? block : ->(value) { pattern[0] === value }
    to_a.slice_when { |value, _| test.call(value) }
  end

  def slice_when(&block) = to_a.slice_when(&block)
end

class Array
  def to_ary = self
  def assoc(key) = find { |entry| entry.is_a?(Array) && entry[0] == key }

  def rassoc(value) = find { |entry| entry.is_a?(Array) && entry.size > 1 && entry[1] == value }

  def chunk_while(&block) = slice_when { |a, b| !block.call(a, b) }

  def cycle(count = nil, &block)
    return count ? to_enum(:cycle, count) : to_enum(:cycle) unless block

    until empty? || (count && count <= 0)
      each(&block)
      count -= 1 if count
    end
    nil
  end

  def collect_concat(&block) = flat_map(&block)

  def minmax_by(&block) = [min_by(&block), max_by(&block)]

  def each_entry(&block)
    return to_enum(:each_entry) unless block

    each(&block)
  end

  def one?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 2) == 1

  def none?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 0

  def permutation(size = self.size, &block)
    return to_enum(:permutation, size) unless block

    __permute(size, [], [], &block) if size >= 0 && size <= self.size
    self
  end

  private def __permute(size, taken, picked, &block)
    return block.call(picked.dup) if picked.size == size

    each_index do |i|
      next if taken.include?(i)

      __permute(size, taken + [i], picked + [self[i]], &block)
    end
  end
end

class Hash
  def to_proc = lambda { |key| self[key] }
  def value?(value) = values.include?(value)

  def has_value?(value) = values.include?(value)

  # (these and their kin do not call a subclass's own [], []=, key? or fetch, as CRuby's do not: __core__, below)
  def fetch_values(*keys, &block)
    me = self
    keys.map { |key| block ? me.__core__fetch(key, &block) : me.__core__fetch(key) }
  end

  def store(key, value)
    me = self
    me.__core__op_aset(key, value)
    value
  end

  def assoc(key)
    me = self
    me.__core__each_pair { |name, value| return [name, value] if name == key }
    nil
  end

  def replace(other)
    me = self
    me.__core__clear
    other.each_pair { |key, value| me.__core__op_aset(key, value) }
    me
  end

  def reject!(&block)
    return to_enum(:reject!) unless block

    before = size
    delete_if(&block)
    before == size ? nil : self
  end

  def transform_values!(&block)
    return to_enum(:transform_values!) unless block

    me = self
    me.__core__keys.each { |key| me.__core__op_aset(key, block.call(me.__core__op_aref(key))) }
    me
  end

  def rassoc(value)
    each { |key, other| return [key, other] if other == value }
    nil
  end

  def sort_by(&block) = block ? to_a.sort_by(&block) : to_enum(:sort_by)

  def group_by(&block) = block ? to_a.group_by(&block) : to_enum(:group_by)

  def filter_map(&block) = block ? to_a.filter_map(&block) : to_enum(:filter_map)

  def flat_map(&block) = block ? to_a.flat_map(&block) : to_enum(:flat_map)

  def collect_concat(&block) = block ? to_a.flat_map(&block) : to_enum(:collect_concat)

  def minmax_by(&block) = block ? to_a.minmax_by(&block) : to_enum(:minmax_by)

  def each_entry(&block)
    return to_enum(:each_entry) unless block

    to_a.each(&block)
    self
  end

  def none?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 0

  def one?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 2) == 1

  def uniq(&block) = block ? to_a.uniq(&block) : to_a.uniq

  def chunk_while(&block) = to_a.chunk_while(&block)

  def sort(&block) = block ? to_a.sort(&block) : to_a.sort

  def tally(*into) = into.empty? ? to_a.tally : to_a.tally(into[0])

  def take(count) = first(count)

  def drop(count) = to_a.drop(count)

  def cycle(count = nil, &block)
    return count ? to_enum(:cycle, count) : to_enum(:cycle) unless block

    to_a.cycle(count, &block)
  end

  def zip(*others)
    lists = others.map(&:to_a)
    to_a.map.with_index { |value, index| [value, *lists.map { |list| list[index] }] }
  end

  def take_while(&block) = block ? to_a.take_while(&block) : to_enum(:take_while)

  def first(count = nil) = count ? to_a.first(count) : to_a.first

  def count(*pair, &block)
    return size if pair.empty? && !block

    block ? to_a.count(&block) : to_a.count(pair[0])
  end

  def min(count = nil, &block) = Enumerable.__extreme(to_a, count, block, false)

  def max(count = nil, &block) = Enumerable.__extreme(to_a, count, block, true)

  def minmax = to_a.minmax

  def to_h(&block) = block ? to_a.to_h(&block) : self

  def each_slice(size, &block)
    return to_enum(:each_slice, size) unless block

    to_a.each_slice(size, &block)
    self
  end

  def each_cons(size, &block)
    return to_enum(:each_cons, size) unless block

    to_a.each_cons(size, &block)
    self
  end

  def shift
    return nil if empty?

    key = keys.first
    [key, delete(key)]
  end

  def compact!
    size = self.size
    delete_if { |_key, value| value.nil? }
    size == self.size ? nil : self
  end

  def transform_keys!(names = nil, &block)
    return to_enum(:transform_keys!) unless names || block

    pairs = map { |key, value| [names&.key?(key) ? names[key] : (block ? block.call(key) : key), value] }
    me = self
    me.__core__clear
    pairs.each { |key, value| me.__core__op_aset(key, value) }
    self
  end
end

class Range
  # (a builtin answers these for the blocks and arguments it knows; the rest go through the Array)
  def sum(start = 0, &block) = block ? to_a.sum(start, &block) : to_a.sum(start)

  def collect_concat(&block) = block ? to_a.flat_map(&block) : to_enum(:collect_concat)

  def partition(&block) = block ? to_a.partition(&block) : to_enum(:partition)

  def group_by(&block) = block ? to_a.group_by(&block) : to_enum(:group_by)

  def sort_by(&block) = block ? to_a.sort_by(&block) : to_enum(:sort_by)

  def min_by(count = nil, &block)
    return count ? to_enum(:min_by, count) : to_enum(:min_by) unless block

    count ? to_a.min_by(count, &block) : to_a.min_by(&block)
  end

  def max_by(count = nil, &block)
    return count ? to_enum(:max_by, count) : to_enum(:max_by) unless block

    count ? to_a.max_by(count, &block) : to_a.max_by(&block)
  end

  def minmax_by(&block) = block ? to_a.minmax_by(&block) : to_enum(:minmax_by)

  def each_entry(&block)
    return to_enum(:each_entry) unless block

    to_a.each(&block)
    self
  end

  def none?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 0

  def one?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 2) == 1

  def uniq(&block) = block ? to_a.uniq(&block) : to_a.uniq

  def chunk_while(&block) = to_a.chunk_while(&block)

  def sort(&block) = block ? to_a.sort(&block) : to_a.sort

  def tally(*into) = into.empty? ? to_a.tally : to_a.tally(into[0])

  def take(count) = first(count)

  def drop(count) = to_a.drop(count)

  def cycle(count = nil, &block)
    return count ? to_enum(:cycle, count) : to_enum(:cycle) unless block

    to_a.cycle(count, &block)
  end

  def zip(*others)
    lists = others.map(&:to_a)
    to_a.map.with_index { |value, index| [value, *lists.map { |list| list[index] }] }
  end

  def compact = to_a

  def any?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 1

  def count(*value, &block)
    return to_a.count(&block) if block

    value.empty? ? to_a.size : to_a.count(value[0])
  end

  def each_slice(size, &block)
    return to_enum(:each_slice, size) unless block

    to_a.each_slice(size, &block)
    self
  end

  def each_cons(size, &block)
    return to_enum(:each_cons, size) unless block

    to_a.each_cons(size, &block)
    self
  end

  def reverse_each(&block)
    return to_enum(:reverse_each) unless block

    to_a.reverse_each(&block)
    self
  end
end

class Set
  def inject(*args, &block) = to_a.inject(*args, &block)

  def reduce(*args, &block) = to_a.inject(*args, &block)

  def collect_concat(&block) = block ? to_a.flat_map(&block) : to_enum(:collect_concat)

  def minmax_by(&block) = block ? to_a.minmax_by(&block) : to_enum(:minmax_by)

  def one?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 2) == 1

  def none?(*pattern, &block) = Enumerable.__matches(self, pattern, block, 1) == 0

  def chunk_while(&block) = to_a.chunk_while(&block)

  def drop(count) = to_a.drop(count)

  def cycle(count = nil, &block)
    return count ? to_enum(:cycle, count) : to_enum(:cycle) unless block

    to_a.cycle(count, &block)
  end

  def min(count = nil, &block) = Enumerable.__extreme(to_a, count, block, false)

  def max(count = nil, &block) = Enumerable.__extreme(to_a, count, block, true)

  def each_entry(&block)
    return to_enum(:each_entry) unless block

    each(&block)
  end

  def each_cons(size, &block)
    return to_enum(:each_cons, size) unless block

    to_a.each_cons(size, &block)
    self
  end
end

class Symbol
  def match(pattern, position = 0)
    pattern = Regexp.new(pattern) if pattern.is_a?(String)
    pattern.match(name, position)
  end

  def match?(pattern, position = 0)
    pattern = Regexp.new(pattern) if pattern.is_a?(String)
    pattern.match?(name, position)
  end
end

class Rational
  def coerce(other)
    case other
    when Integer then [Rational(other, 1), self]
    when Float then [other, to_f]
    when Rational then [other, self]
    else raise TypeError, "#{other.class} can't be coerced into Rational"
    end
  end
end

module FileUtils
  # mkdir_p(paths, mode: bits): the new directories have the mode (the runtime's takes a path or a list, and no mode)
  def self.__super__mkdir_p(paths, mode: nil, noop: nil, verbose: nil)
    me = self
    made = []
    [paths].flatten.each do |path|
      path = path.to_path if path.respond_to?(:to_path)
      steps = []
      until File.directory?(path)
        steps << path
        break if File.dirname(path) == path
        path = File.dirname(path)
      end
      made.concat(steps)
    end
    me.__core__mkdir_p(paths)
    made.each { |path| File.chmod(mode, path) } if mode
    [paths].flatten
  end

  # Removes a file or a directory with what is in it (tmpdir's, after its block)
  def self.__super__remove_entry(path, force = false) = force ? FileUtils.rm_rf(path) : FileUtils.rm_r(path)
  def self.__super__remove_entry_secure(path, force = false) = FileUtils.remove_entry(path, force)
end

class Random
  # Bytes of the system's own generator (tmpdir's names)
  def self.__super__urandom(size) = SecureRandom.random_bytes(size)
end

class File
  # What the mode of a file says (the runtime's stat has mode, size and the kinds file?, directory? and symlink?)
  class Stat
    def __bits(mask)
      me = self
      me.mode & mask
    end

    def socket? = __bits(0o170000) == 0o140000
    def blockdev? = __bits(0o170000) == 0o060000
    def chardev? = __bits(0o170000) == 0o020000
    def pipe? = __bits(0o170000) == 0o010000
    def setuid? = __bits(0o4000) != 0
    def setgid? = __bits(0o2000) != 0
    def sticky? = __bits(0o1000) != 0
    def world_readable? = __bits(0o004) == 0 ? nil : __bits(0o777)
    def world_writable? = __bits(0o002) == 0 ? nil : __bits(0o777)

    def ftype
      case __bits(0o170000)
      when 0o100000 then "file"
      when 0o040000 then "directory"
      when 0o120000 then "link"
      when 0o140000 then "socket"
      when 0o060000 then "blockSpecial"
      when 0o020000 then "characterSpecial"
      when 0o010000 then "fifo"
      else "unknown"
      end
    end
  end
end

class Dir
  def self.foreach(path, &block)
    return Dir.entries(path).each unless block

    Dir.entries(path).each(&block)
    nil
  end

  def self.each_child(path, &block)
    return Dir.children(path).each unless block

    Dir.children(path).each(&block)
    nil
  end
end

class Regexp
  # The global limit of a match's time: kept and answered, but no match is stopped by it
  def self.__super__timeout = @__timeout
  def self.__super__timeout=(seconds)
    raise ArgumentError, "invalid timeout: #{seconds.inspect}" if seconds && seconds.to_f <= 0
    @__timeout = seconds&.to_f
  end

  # the group names in the order of the source (an escaped character is skipped)
  def names = source.scan(/\\.|\(\?<([A-Za-z_]\w*)>/m).flatten.compact.uniq

  def options
    text = inspect
    flags = text[text.rindex("/"), text.size]
    (flags.include?("i") ? 1 : 0) | (flags.include?("x") ? 2 : 0) | (flags.include?("m") ? 4 : 0)
  end
end

class MatchData
  def to_a = [self[0], *captures]

  def length = to_a.length

  def size = to_a.length

  def deconstruct = captures

  def names = regexp.names

  def named_captures(symbolize_names: false) = names.to_h { |name| [symbolize_names ? name.to_sym : name, self[name]] }

  def values_at(*indexes) = to_a.values_at(*indexes)
end

class Exception
  def full_message(highlight: false, order: :top)
    lines = backtrace || []
    head = "#{lines.first || $PROGRAM_NAME}: #{message} (#{self.class})"
    [head, *lines.drop(1).map { |line| "\tfrom #{line}" }].join("\n")
  end
end

class String
  # (the core to_s: a subclass that defines its own, as SafeBuffer does, still answers a plain String here)
  def to_str
    me = self
    me.__core__to_s
  end

  def chr = self[0, 1]

  def hex = __radix(16)

  def oct = __radix(8)

  private def __radix(base)
    text = lstrip
    negative = text.start_with?("-")
    text = text[1, text.size - 1] if text.start_with?("-", "+")
    prefix = text[0, 2].downcase
    if prefix == "0x"
      base = 16
      text = text[2, text.size - 2]
    elsif base == 8 && prefix == "0b"
      base = 2
      text = text[2, text.size - 2]
    end
    number = text.to_i(base)
    negative ? -number : number
  end

  def clear = replace("")

  private def __normalize(form, ask)
    index = %i[nfc nfd nfkc nfkd].index(form)
    raise ArgumentError, "Invalid normalization form #{form}." unless index

    case encoding
    when Encoding::UTF_8 then __mrbbc_normalize(index, ask)
    when Encoding::US_ASCII then ask ? true : dup
    else raise Encoding::CompatibilityError, "Unicode Normalization not appropriate for #{encoding}"
    end
  end

  def unicode_normalize(form = :nfc) = __normalize(form, false)

  def unicode_normalize!(form = :nfc) = replace(__normalize(form, false))

  def unicode_normalized?(form = :nfc) = __normalize(form, true)

  def succ! = replace(succ)

  def next! = replace(succ)

  def __super__upcase!; me = self; other = me.upcase; other == me ? nil : me.replace(other); end
  def __super__downcase!; me = self; other = me.downcase; other == me ? nil : me.replace(other); end
  def __super__capitalize!; me = self; other = me.capitalize; other == me ? nil : me.replace(other); end
  def __super__swapcase!; me = self; other = me.swapcase; other == me ? nil : me.replace(other); end
  def __super__squeeze!(*sets); me = self; other = sets.empty? ? me.squeeze : me.squeeze(sets[0]); other == me ? nil : me.replace(other); end
  def __super__reverse!; me = self; me.__core__reverse!; end

  # delete, count of several sets (a character of every one of them), and of a splat
  def __super__lines(separator = $/, chomp: false, &block); me = self
    found = chomp ? me.each_line(separator, chomp: true).to_a : me.each_line(separator).to_a
    return found unless block

    found.each(&block)
    me
  end

  def __super__delete(*sets); me = self
    raise ArgumentError, "wrong number of arguments (given 0, expected 1+)" if sets.empty?
    return me.__core__delete(sets[0]) if sets.size == 1
    kept = me.chars.reject { |char| sets.all? { |set| char.__core__delete(set).empty? } }.join
    kept.force_encoding(me.encoding)
  end

  def __super__count(*sets); me = self
    raise ArgumentError, "wrong number of arguments (given 0, expected 1+)" if sets.empty?
    return me.__core__count(sets[0]) if sets.size == 1
    me.chars.count { |char| sets.all? { |set| char.__core__delete(set).empty? } }
  end

  def delete!(*sets)
    kept = delete(*sets)
    kept == self ? nil : replace(kept)
  end

  def dump
    # (the characters of a UTF-8 String past ASCII are \u escapes, any other byte past it is \xNN)
    return b.inspect if ascii_only? || encoding != Encoding::UTF_8

    chars.map do |char|
      if char.ascii_only? then char == "#" ? char : char.b.inspect[1..-2]
      elsif !char.valid_encoding? then char.b.inspect[1..-2]
      else format(char.ord > 0xffff ? "\\u{%X}" : "\\u%04X", char.ord)
      end
    end.join.gsub(/#(?=[{$@])/) { "\\#" }.then { |text| "\"#{text}\"" }
  end
end

class Integer
  # chr(encoding): the character of the code point self (chr of no argument is the runtime's)
  def __super__chr(*args); me = self
    return me.__core__chr if args.empty?
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    enc = args[0].is_a?(Encoding) ? args[0] : Encoding.find(args[0])
    if enc == Encoding::UTF_8
      raise RangeError, "#{self} out of char range" if self < 0 || self > 0x10ffff
      raise RangeError, "invalid codepoint 0x#{to_s(16).upcase} in UTF-8" if self >= 0xd800 && self <= 0xdfff
      return [self].pack('U')
    end
    raise RangeError, "#{self} out of char range" if self < 0
    # (CRuby 4.0.10's message; 4.0.6 says "out of char range")
    raise RangeError, "invalid codepoint 0x#{to_s(16).upcase} in #{enc.name}" if self > 255
    raise RangeError, "invalid codepoint 0x#{to_s(16).upcase} in US-ASCII" if enc == Encoding::US_ASCII && self > 127
    [self].pack('C').force_encoding(enc)
  end
  def to_int = self
  def to_c = Complex(self, 0)
  def rationalize(eps = nil) = Rational(self, 1)
  def pred = self - 1

  def ord = self

  def magnitude = abs

  def integer? = true

  def gcd(other)
    a = abs
    b = other.abs
    a, b = b, a % b until b == 0
    a
  end

  def lcm(other) = self == 0 || other == 0 ? 0 : (self / gcd(other) * other).abs

  def digits(base = 10)
    raise Math::DomainError, "out of domain" if self < 0

    rest = self
    found = [rest % base]
    found << (rest % base) while (rest /= base) > 0
    found
  end

  def fdiv(other) = to_f / other

  def modulo(other) = self % other

  def remainder(other)
    rest = self % other
    rest != 0 && (self < 0) != (other < 0) ? rest - other : rest
  end

  def pow(exponent, modulus = nil)
    return self**exponent if modulus.nil?

    result = 1
    base = self % modulus
    while exponent > 0
      result = result * base % modulus if exponent & 1 == 1
      base = base * base % modulus
      exponent >>= 1
    end
    result % modulus
  end

  def coerce(other)
    return [other, self] if other.is_a?(Integer)

    [Float(other), to_f]
  end
end

class Float
  def to_int = to_i
  def integer? = false

  def magnitude = abs

  def fdiv(other) = self / other

  def modulo(other) = self % other

  def coerce(other) = [Float(other), self]
end

class Proc
  def >>(other) = __compose(other, self)

  def <<(other) = __compose(self, other)

  def yield(*args) = call(*args)

  def curry(count = nil)
    count ||= arity < 0 ? -arity - 1 : arity
    __curry(count, [])
  end

  private def __compose(outer, inner) = lambda { |*args, **options| outer.call(inner.call(*args, **options)) }

  private def __curry(count, given)
    lambda do |*args|
      all = given + args
      all.size >= count ? call(*all) : __curry(count, all)
    end
  end
end

class Struct
  include Enumerable

  def to_h(&block)
    pairs = members.map { |name| [name, self[name]] }
    return pairs.to_h unless block

    pairs.map { |name, value| block.call(name, value) }.to_h
  end

  def to_a = members.map { |name| self[name] }

  def deconstruct = to_a

  def values = to_a

  def each(&block)
    return to_enum(:each) unless block

    to_a.each(&block)
    self
  end

  def each_pair(&block)
    return to_enum(:each_pair) unless block

    to_h.each(&block)
    self
  end

  def size = members.size
  def length = members.size

  def values_at(*indexes) = to_a.values_at(*indexes)

  def dig(name, *rest)
    value = name.is_a?(Integer) && (name >= size || name < -size) ? nil : self[name]
    rest.empty? || value.nil? ? value : value.dig(*rest)
  end
end

# rbconfig.rb is the host's (generated at the CRuby build), so no source list holds it; ActiveSupport reads
# RbConfig::CONFIG["libdir"] at load time (Deprecation::Reporting). The closed world has no installation: these are the
# keys a library reads, with the values of a Linux host.
module RbConfig
  CONFIG = {
    "host_os" => "linux", "target_os" => "linux", "arch" => "x86_64-linux", "ruby_version" => "4.0.0", "MAJOR" => "4",
    "MINOR" => "0", "TEENY" => "0", "libdir" => "/usr/local/lib", "prefix" => "/usr/local",
    "exec_prefix" => "/usr/local", "rubylibprefix" => "/usr/local/lib/ruby", "rubylibdir" => "/usr/local/lib/ruby/4.0.0",
    "rubyarchdir" => "/usr/local/lib/ruby/4.0.0/x86_64-linux", "archdir" => "/usr/local/lib/ruby/4.0.0/x86_64-linux",
    "sitelibdir" => "/usr/local/lib/ruby/site_ruby/4.0.0", "vendorlibdir" => "/usr/local/lib/ruby/vendor_ruby/4.0.0", "SOEXT" => "so",
    "bindir" => "/usr/local/bin", "EXEEXT" => "",
    "ruby_install_name" => "ruby", "RUBY_INSTALL_NAME" => "ruby", "DLEXT" => "so",
    "host_cpu" => "x86_64", "target_cpu" => "x86_64", "RUBY_SO_NAME" => "ruby", "EXECUTABLE_EXTS" => "", "UNICODE_VERSION" => "17.0.0"
  }.freeze

  def self.ruby = File.join(CONFIG["bindir"], CONFIG["ruby_install_name"] + CONFIG["EXEEXT"])
end

# ObjectSpace::WeakMap (ActiveSupport::DescendantsTracker::WeakSet < it): the closed world's objects live as long as the
# program (the collector keeps the map's keys), so a map that holds its keys by identity is the same to a program that
# never lets a key go. Not a collector-aware weak table.
module ObjectSpace
  # Finalizers run when the program ends, after its at_exit blocks (this one is the first registered), as CRuby runs those of the
  # objects still alive then; an object that is collected earlier has its finalizer run then too, not at the collection.
  @finalizers = {}

  def self.define_finalizer(object, callable = nil, &block)
    callable ||= block
    raise ArgumentError, "wrong type argument #{callable.class} (should be callable)" unless callable.respond_to?(:call)
    raise ArgumentError, "cannot define finalizer for #{object.class}" if
      Integer === object || Float === object || Symbol === object || object.nil? || object == true || object == false
    raise FrozenError, "can't modify frozen #{object.class}: #{object.inspect}" if object.frozen?

    (@finalizers[object.object_id] ||= []) << callable
    [0, callable]
  end

  def self.undefine_finalizer(object)
    @finalizers.delete(object.object_id)
    object
  end

  def self.__run_finalizers
    until @finalizers.empty?
      id, callables = @finalizers.shift
      callables.each do |callable|
        callable.call(id)
      rescue StandardError
        nil
      end
    end
  end
  at_exit { ObjectSpace.__run_finalizers }

  # The functions of the objspace extension, which read CRuby's heap: objspace.rb and the gems that require it load, and a call raises
  class << self
    def memsize_of(*) = __no_heap_report
    def memsize_of_all(*) = __no_heap_report
    def count_objects_size(*) = __no_heap_report
    def count_symbols(*) = __no_heap_report
    def count_tdata_objects(*) = __no_heap_report
    def count_imemo_objects(*) = __no_heap_report
    def reachable_objects_from(*) = __no_heap_report
    def trace_object_allocations(*) = __no_heap_report
    def trace_object_allocations_start(*) = __no_heap_report
    def trace_object_allocations_stop(*) = __no_heap_report
    def trace_object_allocations_clear(*) = __no_heap_report
    def allocation_sourcefile(*) = __no_heap_report
    def allocation_sourceline(*) = __no_heap_report
    def allocation_class_path(*) = __no_heap_report
    def allocation_method_id(*) = __no_heap_report
    def allocation_generation(*) = __no_heap_report
    def _dump(*) = __no_heap_report
    def _dump_all(*) = __no_heap_report
    def _dump_shapes(*) = __no_heap_report

    private def __no_heap_report = raise(NotImplementedError, "objspace reads CRuby's heap, which a compiled program does not have")
  end

  class WeakMap
    include Enumerable

    def initialize = @map = {}.compare_by_identity

    def []=(key, value)
      @map[key] = value
    end

    def [](key) = @map[key]

    def key?(key) = @map.key?(key)
    alias_method :include?, :key?
    alias_method :member?, :key?

    def delete(key)
      return @map.delete(key) if @map.key?(key)
      block_given? ? yield(key) : nil
    end

    def keys = @map.keys
    def values = @map.values
    def size = @map.size
    alias_method :length, :size

    def each(&block)
      return to_enum(:each) unless block
      @map.each(&block)
      self
    end
    alias_method :each_pair, :each

    def each_key(&block)
      @map.each_key(&block)
      self
    end

    def each_value(&block)
      @map.each_value(&block)
      self
    end

    def inspect = "#<#{self.class}:0x0 size=#{size}>"
  end
end

# STAND-IN psych (scripts/mrbbc-cx-ext.rb --prepare leaves it out of the prelude of a build that links the extension)
# psych.so's classes (the C part of Psych, over libyaml): psych's Ruby files name them at load (Psych::Parser::ANY in
# nodes/stream.rb, `class Emitter < Psych::Handler`, the visitors' bases) and psych.rb reads LIBYAML_VERSION. Nothing at load
# parses or dumps a document, so the classes exist and the entry points that need libyaml raise NotImplementedError (a
# program that reads YAML links the extension: scripts/mrbbc-cx-ext.rb's psych).
module Psych
  LIBYAML_VERSION = "0.2.5"

  def self.libyaml_version = [0, 2, 5]

  class Handler
  end

  class Parser
    ANY = 0
    UTF8 = 1
    UTF16LE = 2
    UTF16BE = 3

    def _native_parse(_handler, _yaml, _path)
      raise NotImplementedError, "Psych::Parser#parse needs libyaml, which the closed world does not link"
    end

    def mark = raise(NotImplementedError, "Psych::Parser#mark needs libyaml")
  end

  class Emitter < Handler
    def initialize(_io, _options = nil)
      raise NotImplementedError, "Psych::Emitter needs libyaml, which the closed world does not link"
    end
  end

  class ClassLoader
    private

    # the C part's path2class: the class or module the path names
    def path2class(path)
      path.to_s.split("::").inject(Object) { |scope, name| scope.const_get(name) }
    end
  end

  module Visitors
    class Visitor
    end

    class ToRuby < Visitor
      private

      def build_exception(klass, message)
        klass.allocate.tap { |e| e.send(:initialize, message) }
      end
    end

    class YAMLTree < Visitor
      private

      def private_iv_get(target, prop)
        target.instance_variable_get(:"@#{prop}")
      end
    end
  end
end

# END STAND-IN

# Thread.each_caller_location (Ruby 3.2+; ActiveSupport::BacktraceCleaner picks its implementation by its arity): the frames
# caller_locations has, which are the one stand-in frame of a closed program
def Thread.each_caller_location
  caller_locations(2, 1).each { |location| yield location }
  nil
end

# Thread: green threads. The program is one OS thread, and each thread is a fiber (the runtime's mrbbc_thread) that runs until it
# waits: join, value, sleep, Thread.pass, a lock or an empty queue another thread has to give, a ConditionVariable, or a socket
# (Thread.__park, which the runtime calls too once a thread was made). So a thread that never waits is never interrupted, and a
# blocking call into C (a database query) blocks them all. Threads left when the program ends just stop, as CRuby's do.
#
# Thread variables (i18n and concurrent-ruby keep their state in them) are one table a thread, shared by its fibers, apart from
# Thread#[]
class Thread
  # (what kill raises in the thread, so that its ensures run)
  class Killed__ < Exception; end

  attr_writer :priority, :report_on_exception, :abort_on_exception

  # (the main Thread is made without initialize)
  def priority = @priority || 0
  def report_on_exception = @report_on_exception.nil? || @report_on_exception
  def abort_on_exception = @abort_on_exception || false

  attr_accessor :name, :__state, :__until, :__fd, :__write, :__on, :__seq,
                :__pending, :__fiber, :__timed_out, :__limit

  def self.report_on_exception = @report != false
  def self.report_on_exception=(value)
    @report = value ? true : false
  end
  def self.abort_on_exception = @abort ? true : false
  def self.abort_on_exception=(value)
    @abort = value ? true : false
  end
  def self.main = @main || current
  def self.list = @main ? @threads.dup : [current]
  def self.start(*args, **opts, &block) = new(*args, **opts, &block)
  def self.fork(*args, **opts, &block) = new(*args, **opts, &block)
  def self.exit = current.kill
  def self.kill(thread) = thread.kill
  def self.handle_interrupt(_mask) = yield
  def self.pending_interrupt?(_error = nil) = false
  def self.pass
    __park(0, nil, false, nil) if @main
    nil
  end
  def self.stop
    sleep
    nil
  end

  def self.__register(thread)
    unless @main
      @main = current
      @main.__state = :ready
      @threads = [@main]
      @seq = 0
      __mrbbc_thread(1, proc { |secs, fd, write, on| secs == false ? Thread.__wake(on, true) : Thread.__park(secs, fd, write, on) })
    end
    @threads << thread
  end

  def self.__now = Process.clock_gettime(Process::CLOCK_MONOTONIC)

  # The running thread waits for the time, the file descriptor or the object (all nil: for a wakeup); true when it did not end by
  # the time. What another thread left for it (Thread#raise, kill) is raised here, and the limit of a Timeout.timeout around it.
  def self.__park(secs, fd, write, on)
    me = current
    limit = me.__limit
    stop = secs && __now + secs
    stop = limit if limit && (!stop || limit < stop)
    me.__until = stop
    me.__fd = fd
    me.__write = write
    me.__on = on
    me.__seq = (@seq += 1)
    me.__timed_out = false
    me.__state = :parked
    __switch(me, false)
    if (error = me.__pending)
      me.__pending = nil
      raise error
    end
    raise Timeout::ExitException if limit && me.__timed_out && __now >= limit
    !me.__timed_out
  end

  # one thread that waits for the object, the first that came, or all of them, may go on
  def self.__wake(on, all)
    waiting = @threads.select { |t| t.__state == :parked && t.__on.equal?(on) }
    waiting = [waiting.min_by { |t| t.__seq }] unless all || waiting.empty?
    waiting.each { |t| t.__state = :ready }
    nil
  end

  # runs the next thread that can: the ones after me in the list first, me last
  def self.__switch(me, ends)
    at = @threads.index { |t| t.equal?(me) } || 0
    order = @threads.rotate(at + 1)
    @threads.delete_at(at) if ends
    order.pop if ends
    nxt = nil
    until (nxt = __ready(order))
      # nothing can ever go on: CRuby ends the program with this error in the main thread
      @main.__pending = ThreadError.new("No live threads left. Deadlock?")
    end
    nxt.__state = :ready
    nxt.__until = nxt.__fd = nxt.__on = nil
    return if nxt.equal?(me)
    me.__fiber = Fiber.current unless ends # (the fiber that waits, which may be an Enumerator's in the thread)
    __mrbbc_thread(0, nxt, nxt.__fiber, ends)
  end

  def self.__ready(order)
    loop do
      go = order.any? { |t| t.__state == :ready || t.__pending }
      timers = order.select { |t| t.__until && t.__state == :parked }
      files = order.select { |t| t.__fd && t.__state == :parked }
      return nil if !go && timers.empty? && files.empty?
      unless timers.empty? && files.empty?
        first = timers.map(&:__until).min
        wait = go ? 0 : first && [first - __now, 0].max
        if !files.empty? || wait != 0
          ready = __mrbbc_thread(4, files.map(&:__fd), files.map { |t| t.__write ? true : false }, wait)
          files.each_with_index { |t, i| t.__state = :ready if ready[i] }
        end
        now = __now
        timers.each do |t|
          next unless t.__state == :parked && t.__until <= now
          t.__timed_out = true
          t.__state = :ready
        end
      end
      found = order.find { |t| t.__state == :ready || t.__pending }
      return found if found
    end
  end

  def initialize(*args, **opts, &block)
    ::Kernel.raise(ThreadError, "must be called with a block") unless block
    @report_on_exception = Thread.report_on_exception
    @abort_on_exception = false
    @priority = 0
    @__state = :ready
    Thread.__register(self)
    @__fiber = Fiber.new { __run(block, args, opts) }
  end

  def __run(block, args, opts)
    begin
      if (error = @__pending)
        @__pending = nil
        ::Kernel.raise(error)
      end
      @value = opts.empty? ? block.call(*args) : block.call(*args, **opts)
    rescue Killed__
      nil
    rescue SystemExit => e
      Thread.main.__pending = e
    rescue Exception => e
      @exception = e
      if @report_on_exception
        $stderr.write("#{inspect} terminated with exception (report_on_exception is true):\n#{e.full_message(highlight: false)}")
      end
      Thread.main.__pending = e if @abort_on_exception || Thread.abort_on_exception
    end
    @__state = :dead
    @__fiber = nil
    Thread.__wake(self, true)
    Thread.__switch(self, true)
  end

  def alive? = @__state != :dead
  def stop? = @__state == :dead || (@__state == :parked && !equal?(Thread.current))

  def status
    return @exception ? nil : false if @__state == :dead
    @__state == :parked ? "sleep" : "run"
  end

  def join(limit = nil)
    ::Kernel.raise(ThreadError, "Target thread must not be current thread") if equal?(Thread.current)
    ::Kernel.raise(ThreadError, "Target thread must not be main thread") if equal?(Thread.main)
    stop = limit && Thread.__now + limit
    while alive?
      left = stop && stop - Thread.__now
      return nil if left && left < 0
      Thread.__park(left, nil, false, self)
    end
    ::Kernel.raise(@exception) if @exception
    self
  end

  def value
    join
    @value
  end

  def wakeup
    ::Kernel.raise(ThreadError, "killed thread") unless alive?
    @__state = :ready
    self
  end

  def run
    wakeup
    Thread.pass
    self
  end

  def raise(*args)
    return ::Kernel.raise(*args) if equal?(Thread.current)
    return nil unless alive?
    error = args.empty? ? RuntimeError.new("unhandled exception") : args[0]
    @__pending = error.is_a?(String) ? RuntimeError.new(error) : args.size > 1 ? error.exception(args[1]) : error.exception
    nil
  end

  def kill
    return self unless alive?
    ::Kernel.raise(SystemExit) if equal?(Thread.main) && equal?(Thread.current)
    ::Kernel.raise(Killed__) if equal?(Thread.current)
    @__pending = Killed__.new
    self
  end
  alias terminate kill
  alias exit kill

  def group = nil
  def native_thread_id = Process.pid
  def pending_interrupt?(_error = nil) = !@__pending.nil?
  def backtrace(*) = alive? ? [] : nil
  def key?(name) = !self[name].nil?

  def fetch(name, *default)
    value = self[name]
    return value unless value.nil?
    return yield(name) if block_given?
    ::Kernel.raise(KeyError, "key not found: #{name.to_sym.inspect}") if default.empty?
    default[0]
  end

  def inspect = "#<Thread:0x#{(object_id * 8).to_s(16).rjust(16, "0")}#{"@#{@name}" if @name} #{status || "dead"}>"
  def to_s = inspect

  def thread_variable_get(name)
    @thread_variables && @thread_variables[thread_variable_name(name)]
  end

  def thread_variable_set(name, value)
    (@thread_variables ||= {})[thread_variable_name(name)] = value
  end

  def thread_variable?(name)
    !thread_variable_get(name).nil?
  end

  def thread_variables
    @thread_variables ? @thread_variables.keys : []
  end

  private

  def thread_variable_name(name)
    return name if name.is_a?(Symbol)
    ::Kernel.raise(TypeError, "#{name.inspect} is not a symbol nor a string") unless name.is_a?(String)

    name.to_sym
  end
end

# TCP client sockets: the part of socket.so (left out of a closed program's sources) that Discourse's clients use (redis-client,
# net-http, net-imap, net-pop, excon), over the runtime's mrbbc_sock. No servers, no UDP or Unix sockets and no TLS (OpenSSL is
# a native extension); name resolution blocks without a time limit (resolv_timeout is not kept). A host runtime only.
# KeyError#key and NoMethodError#args (the runtime keeps them with the error; NameError#name and receiver are its own)
class KeyError
  def key = (me = self; me.__error_info(:name))
end
class NameError
  def receiver = (me = self; me.__error_info(:receiver))
end
class KeyError
  def receiver = (me = self; me.__error_info(:receiver))
end
class FrozenError
  def receiver = (me = self; me.__error_info(:receiver))
end
class NoMethodError
  def args = (me = self; me.__error_info(:args))
end

class SocketError < StandardError
end

class IO
  # IO.read and File.read with a length, an offset or an encoding (the runtime reads a whole file of the default one)
  def self.__super__read(path, length = nil, offset = nil, mode: "r", encoding: nil, external_encoding: nil, binmode: false)
    me = self
    text = me.__core__read(path)
    if length || offset
      raise ArgumentError, "negative length #{length} given" if length && length < 0
      size = text.bytesize
      start = offset || 0
      return (length.nil? || length == 0 ? "" : nil) if start >= size
      text = text.byteslice(start, length || size)
      return text.force_encoding(Encoding::BINARY) if length
    end
    named = (encoding || external_encoding || mode.to_s.split(":", 2)[1])
    if named.nil?
      return binmode || mode.to_s.include?("b") ? text.force_encoding(Encoding::BINARY) : text
    end
    if named.is_a?(String)
      raise NotImplementedError, "transcoding a file as it is read is not supported (#{named})" if named.include?(":")
      if named.downcase.start_with?("bom|")
        named = named[4, named.size]
        text = text.byteslice(3, text.bytesize) if text.byteslice(0, 3).bytes == [239, 187, 191]
      end
    end
    text.force_encoding(named)
  end

  # (the runtime keeps no encoding of a file: the one a file opened to be read as text has)
  def __super__external_encoding = Encoding.default_external

  SEEK_SET = 0
  SEEK_CUR = 1
  SEEK_END = 2
  READABLE = 1
  PRIORITY = 2
  WRITABLE = 4
  module WaitReadable
  end

  module WaitWritable
  end

  class EAGAINWaitReadable < Errno::EAGAIN
    include WaitReadable
  end

  class EAGAINWaitWritable < Errno::EAGAIN
    include WaitWritable
  end

  class EINPROGRESSWaitReadable < Errno::EINPROGRESS
    include WaitReadable
  end

  class EINPROGRESSWaitWritable < Errno::EINPROGRESS
    include WaitWritable
  end

  class TimeoutError < IOError
  end

  EWOULDBLOCKWaitReadable = EAGAINWaitReadable
  EWOULDBLOCKWaitWritable = EAGAINWaitWritable
end

# ARGF as a value to compare with or to tell apart (csv/parser.rb); reading from it is not supported
ARGF = Object.new unless defined?(ARGF)

# (the runtime's File does not inherit IO's class methods)
class File
  def self.__super__read(path, length = nil, offset = nil, **opts) = IO.read(path, length, offset, **opts)
  def __super__external_encoding = Encoding.default_external

  # gets and readline with a separator, a limit or chomp (the runtime's take none)
  def __super__gets(separator = $/, limit = nil, chomp: false)
    me = self
    separator, limit = $/, separator if separator.is_a?(Integer)
    return "" if limit == 0
    return if me.eof?

    if limit.nil? && separator == "\n"
      line = me.readline
    elsif limit.nil? && separator.nil?
      line = me.read
    else
      paragraph = separator && separator.empty?
      mark = paragraph ? "\n\n".b : separator&.b
      me.getbyte while paragraph && __mrbbc_newline_next?
      line = "".b
      until me.eof? || (mark && line.end_with?(mark)) || (limit && line.bytesize >= limit)
        line << me.getbyte
      end
      # (a limit does not cut a character)
      line.force_encoding(me.external_encoding || Encoding.default_external)
      line << me.getbyte until line.valid_encoding? || me.eof? || limit.nil? || line.bytesize > limit + 3
      me.getbyte while paragraph && __mrbbc_newline_next?
      separator = "\n" if paragraph
    end
    chomp && separator ? line.chomp(separator) : line
  end

  def __mrbbc_newline_next?
    me = self
    return false if me.eof?

    at = me.pos
    byte = me.getbyte
    me.seek(at)
    byte == 10
  end
  private :__mrbbc_newline_next?

  def __super__readline(separator = $/, limit = nil, chomp: false)
    __super__gets(separator, limit, chomp: chomp) || raise(EOFError, "end of file reached")
  end

  def __super__readlines(chomp: false)
    me = self
    lines = []
    lines << (chomp ? me.readline.chomp : me.readline) until me.eof?
    lines
  end

  # path(name): the String of a path, or of an object with to_path
  def self.__super__path(name)
    name = name.to_path if !name.is_a?(String) && name.respond_to?(:to_path)
    name = name.to_str if !name.is_a?(String) && name.respond_to?(:to_str)
    raise TypeError, "no implicit conversion of #{name.nil? ? "nil" : name.class} into String" unless name.is_a?(String)
    raise ArgumentError, "path name contains null byte" if name.include?("\0")

    name
  end

  # readlines(path) with a separator or a limit (the runtime's takes a path, and chomp:)
  def self.__super__readlines(path, separator = $/, limit = nil, chomp: false)
    me = self
    lines = []
    me.open(path) do |file|
      while (line = file.gets(separator, limit, chomp: chomp))
        lines << line
      end
    end
    lines
  end

  # foreach(path) { |line| }: each line of the file as it is read; without a block an Enumerator
  def self.__super__foreach(path, chomp: false, &block)
    me = self
    return Enumerator.new { |lines| me.foreach(path, chomp: chomp) { |line| lines << line } } unless block

    me.open(path) { |file| file.each_line { |line| block.call(chomp ? line.chomp : line) } }
    nil
  end
end

class Addrinfo
  attr_reader :ip_address, :ip_port

  def self.tcp(host, port)
    getaddrinfo(host, port).first
  end

  def self.getaddrinfo(nodename, service, family = nil, socktype = nil, protocol = nil, flags = nil, timeout: nil)
    ips = __mrbbc_sock(0, nodename.to_s)
    raise SocketError, "getaddrinfo: Name or service not known" unless ips
    ips.map { |ip| new(ip, service.to_i) }
  end

  # the address of a UNIX domain socket
  def self.unix(path, _socktype = nil) = new(nil, nil, path)

  def initialize(ip_address, ip_port, unix_path = nil)
    @ip_address = ip_address
    @ip_port = ip_port
    @unix_path = unix_path
  end

  def unix_path = @unix_path || raise(SocketError, "need AF_UNIX address")
  def unix? = !@unix_path.nil?
  def ip? = @unix_path.nil?
  def afamily = @unix_path ? 1 : @ip_address.include?(":") ? 10 : 2
  def ipv6? = afamily == 10
  def ipv4? = afamily == 2

  def connect(timeout: nil)
    socket = Socket.__open(@unix_path ? __mrbbc_sock(12, @unix_path, timeout) : __mrbbc_sock(1, @ip_address, @ip_port, timeout))
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end
end

class BasicSocket
  attr_accessor :autoclose, :sync

  def self.__open(fd)
    socket = allocate
    socket.__adopt(fd)
    socket
  end

  def self.for_fd(fd) = __open(fd)

  def __adopt(fd)
    @fd = fd
    @rbuf = "".b
    @sync = true
    @autoclose = true
    self
  end

  def fileno
    __check
    @fd
  end

  def closed? = @fd.nil?
  def to_io = self
  def binmode = self
  def flush = self

  def close
    return if @fd.nil?
    fd = @fd
    @fd = nil
    __mrbbc_sock(4, fd) if @autoclose # (a descriptor that a library owns: libpq's)
    nil
  end

  # how: 0, 1 or 2, or :SHUT_RD, :SHUT_WR, :SHUT_RDWR (and their short names)
  def shutdown(how = 2)
    __check
    __mrbbc_sock(15, @fd, how.is_a?(Integer) ? how : { "RD" => 0, "WR" => 1, "RDWR" => 2 }.fetch(how.to_s.delete_prefix("SHUT_")))
  end

  def close_write
    shutdown(1)
    nil
  end

  def close_read
    shutdown(0)
    nil
  end

  # accept of a listening socket (UNIXServer): the descriptor of the next connection, or nil when none waits
  def __accept
    __check
    fd = __mrbbc_sock(13, @fd)
    fd == :wait ? nil : fd
  end

  def __check
    raise IOError, "closed stream" if @fd.nil?
  end

  # wait(events, timeout): the events that are ready, or nil after the timeout; wait(timeout) is wait_readable's
  def wait(*args)
    return wait_readable(args[0]) if args.size != 2 || args.any?(Symbol)
    events, timeout = args
    __check
    read = events.anybits?(IO::READABLE)
    write = events.anybits?(IO::WRITABLE)
    raise NotImplementedError, "waiting for urgent data alone is not supported" unless read || write # (IO::PRIORITY)
    if read && write
      deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + timeout if timeout
      while (ready = __ready).zero?
        return if deadline && Process.clock_gettime(Process::CLOCK_MONOTONIC) >= deadline
        wait_readable(0.01)
      end
      ready
    elsif read
      IO::READABLE if wait_readable(timeout)
    elsif wait_writable(timeout)
      IO::WRITABLE
    end
  end

  def __ready = (wait_readable(0) ? IO::READABLE : 0) | (wait_writable(0) ? IO::WRITABLE : 0)

  def wait_readable(timeout = nil)
    __check
    return self unless @rbuf.empty?
    __mrbbc_sock(5, @fd, false, timeout) ? self : nil
  end

  def wait_writable(timeout = nil)
    __check
    __mrbbc_sock(5, @fd, true, timeout) ? self : nil
  end

  def setsockopt(level, option = nil, value = nil)
    __check
    level = __level(level)
    __mrbbc_sock(6, @fd, level, __option(level, option), value == true ? 1 : value == false ? 0 : value.to_i)
    0
  end

  def __level(level)
    case level.to_s
    when "SOL_SOCKET", "SOCKET" then 1
    when "IPPROTO_TCP", "TCP" then 6
    else level.to_i
    end
  end

  # (Linux's numbers)
  def __option(level, option)
    case option.to_s
    when "SO_KEEPALIVE", "KEEPALIVE" then 9
    when "SO_REUSEADDR", "REUSEADDR" then 2
    when "TCP_NODELAY", "NODELAY" then 1
    when "TCP_KEEPIDLE", "KEEPIDLE" then 4
    when "TCP_KEEPINTVL", "KEEPINTVL" then 5
    when "TCP_KEEPCNT", "KEEPCNT" then 6
    else option.to_i
    end
  end

  # the next bytes: nil at the end, :wait when none have come
  def __recv(size)
    __check
    return __mrbbc_sock(2, @fd, size) if @rbuf.empty?
    data = @rbuf.byteslice(0, size)
    @rbuf = @rbuf.byteslice(data.bytesize, @rbuf.bytesize - data.bytesize)
    data
  end

  def read_nonblock(size, buffer = nil, exception: true)
    data = __recv(size)
    if data == :wait
      raise IO::EAGAINWaitReadable, "Resource temporarily unavailable - read would block" if exception
      return :wait_readable
    end
    if data.nil?
      raise EOFError, "end of file reached" if exception
      return nil
    end
    buffer ? buffer.replace(data) : data
  end

  def write_nonblock(string, exception: true)
    __check
    sent = __mrbbc_sock(3, @fd, string.to_s)
    return sent unless sent == :wait
    raise IO::EAGAINWaitWritable, "Resource temporarily unavailable - write would block" if exception
    :wait_writable
  end

  def readpartial(size, buffer = nil)
    data = __recv(size)
    while data == :wait
      wait_readable
      data = __recv(size)
    end
    raise EOFError, "end of file reached" if data.nil?
    buffer ? buffer.replace(data) : data
  end

  def read(size = nil, buffer = nil)
    result = "".b
    until size && result.bytesize >= size
      data = __recv(size ? size - result.bytesize : 16384)
      break if data.nil?
      data == :wait ? wait_readable : result << data
    end
    buffer&.replace(result)
    return nil if size && size > 0 && result.empty?
    buffer || result
  end

  def gets(separator = "\n", limit = nil, chomp: false)
    __check
    mark = separator.to_s.b
    at = @rbuf.byteindex(mark)
    until at || (limit && @rbuf.bytesize >= limit)
      data = __mrbbc_sock(2, @fd, 16384)
      break if data.nil?
      if data == :wait
        __mrbbc_sock(5, @fd, false, nil)
      else
        @rbuf = @rbuf + data
        at = @rbuf.byteindex(mark)
      end
    end
    return nil if @rbuf.empty?
    size = at ? at + mark.bytesize : @rbuf.bytesize
    size = limit if limit && limit < size
    line = __recv(size)
    chomp ? line.chomp(separator) : line
  end

  def readline(separator = "\n", limit = nil, chomp: false)
    gets(separator, limit, chomp: chomp) || raise(EOFError, "end of file reached")
  end

  def eof?
    __check
    return false unless @rbuf.empty?
    loop do
      data = __mrbbc_sock(2, @fd, 1)
      return true if data.nil?
      if data == :wait
        __mrbbc_sock(5, @fd, false, nil)
      else
        @rbuf = data
        return false
      end
    end
  end

  def write(*strings)
    __check
    total = 0
    strings.each do |string|
      string = string.to_s.b
      done = 0
      while done < string.bytesize
        sent = __mrbbc_sock(3, @fd, string.byteslice(done, string.bytesize - done))
        sent == :wait ? wait_writable : done += sent
      end
      total += done
    end
    total
  end

  def <<(string)
    write(string)
    self
  end

  # a connected socket, as CRuby's
  def connect_nonblock(address = nil, exception: true)
    __check
    raise Errno::EISCONN, "Socket is already connected" if exception
    0
  end
end

# an end of a pipe (IO.pipe, Open3.popen3): a socket's buffer over a pipe's descriptor, whose text is of the default encoding
class IO::Pipe__ < BasicSocket
  attr_accessor :close_on_exec

  def close_on_exec? = true
  def tty? = false
  def isatty = false
  def set_encoding(*) = self

  def read(size = nil, buffer = nil)
    data = super
    size.nil? ? data.force_encoding(Encoding.default_external) : data
  end

  def gets(separator = "\n", limit = nil, chomp: false)
    return read.then { |rest| rest.empty? ? nil : rest } if separator.nil?
    super&.force_encoding(Encoding.default_external)
  end

  def each_line(chomp: false)
    return to_enum(:each_line, chomp: chomp) unless block_given?
    while (line = gets(chomp: chomp))
      yield line
    end
    self
  end

  def readlines(chomp: false) = each_line(chomp: chomp).to_a

  def puts(*lines)
    lines = [""] if lines.empty?
    lines.flatten.each { |line| write(line.to_s.end_with?("\n") ? line.to_s : "#{line}\n") }
    nil
  end

  def print(*texts)
    texts.each { |text| write(text) }
    nil
  end
end

class IO
  # select over sockets and pipes (any other IO is always ready)
  def self.__super__select(reads, writes = nil, errors = nil, timeout = nil)
    reads = reads.to_a
    writes = writes.to_a
    raise ArgumentError, "time interval must not be negative" if timeout && timeout < 0
    if reads.size == 1 && writes.empty? && reads[0].to_io.is_a?(BasicSocket)
      return reads[0].to_io.wait_readable(timeout) ? [reads, [], []] : nil
    end
    if writes.size == 1 && reads.empty? && writes[0].to_io.is_a?(BasicSocket)
      return writes[0].to_io.wait_writable(timeout) ? [[], writes, []] : nil
    end
    if reads.empty? && writes.empty?
      timeout ? sleep(timeout) : sleep
      return
    end
    deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + timeout if timeout
    loop do
      ready = [reads.select { |io| (to = io.to_io).is_a?(BasicSocket) ? to.wait_readable(0) : true },
               writes.select { |io| (to = io.to_io).is_a?(BasicSocket) ? to.wait_writable(0) : true }, []]
      return ready unless ready[0].empty? && ready[1].empty?
      return if deadline && Process.clock_gettime(Process::CLOCK_MONOTONIC) >= deadline
      sleep(0.002)
    end
  end

  def self.pipe(*_encodings, **_options)
    ends = __mrbbc_sock(7).map { |fd| IO::Pipe__.__open(fd) }
    return ends unless block_given?
    begin
      yield(*ends)
    ensure
      ends.each { |io| io.close unless io.closed? }
    end
  end
end

# the thread that waits for a child (Process.detach, Open3): its value is the child's Process::Status
class Process::Waiter < Thread
  attr_reader :pid

  def initialize(pid)
    @pid = pid
    super() do
      pause = 0.001
      until (status = __mrbbc_sock(9, pid))
        sleep pause
        pause = [pause * 2, 0.02].min
      end
      status
    end
  end
end

module Process
  def self.detach(pid) = Process::Waiter.new(pid)

  # (a negative signal, or a name after "-", goes to the process group)
  def self.kill(signal, *pids)
    raise ArgumentError, "wrong number of arguments (given 1, expected 2+)" if pids.empty?
    group = signal.is_a?(Integer) ? signal < 0 : signal.to_s.start_with?("-")
    signal = signal.is_a?(Integer) ? -signal : signal.to_s.delete_prefix("-") if group
    pids.each { |pid| __mrbbc_sock(10, group ? -pid : pid, signal) }
    pids.size
  end
end

module Open3
  def self.popen3(*cmd, **options, &block) = __popen(cmd, options, [true, true, true], block)
  def self.popen2(*cmd, **options, &block) = __popen(cmd, options, [true, true, false], block)
  def self.popen2e(*cmd, **options, &block) = __popen(cmd, options, [true, true, :out], block)

  def self.__popen(cmd, options, streams, block)
    env = cmd.first.is_a?(Hash) ? cmd.shift.map { |k, v| v.nil? ? k.to_s : "#{k}=#{v}" } : []
    options.each_key do |key|
      raise NotImplementedError, "Open3's option #{key.inspect} is not supported" unless %i[pgroup chdir new_pgroup close_others].include?(key)
    end
    argv = cmd.size == 1 && cmd[0].is_a?(String) ? ["/bin/sh", "-c", cmd[0]] : cmd.map { |c| c.is_a?(Array) ? c[0] : c }
    pipes = streams.map { |s| s == true ? __mrbbc_sock(7) : nil }
    child = [pipes[0][0], pipes[1][1], pipes[2] ? pipes[2][1] : streams[2] == :out ? pipes[1][1] : -1]
    mine = [pipes[0][1], pipes[1][0], pipes[2] && pipes[2][0]].compact.map { |fd| IO::Pipe__.__open(fd) }
    begin
      pid = __mrbbc_sock(8, argv, env, child, options[:pgroup] ? true : false, options[:chdir]&.to_s)
    rescue SystemCallError
      mine.each(&:close)
      raise
    ensure
      child.uniq.each { |fd| __mrbbc_sock(4, fd) if fd >= 0 }
    end
    waiter = Process.detach(pid)
    return [*mine, waiter] unless block
    begin
      block.call(*mine, waiter)
    ensure
      mine.each { |io| io.close unless io.closed? }
      waiter.join
    end
  end
end

class UNIXSocket < BasicSocket
  attr_reader :path

  def self.new(path)
    socket = __open(__mrbbc_sock(12, path, nil))
    socket.__path("")
    socket
  end

  def self.open(path)
    socket = new(path)
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end

  def self.pair(*)
    ends = __mrbbc_sock(14).map { |fd| UNIXSocket.__open(fd).tap { |socket| socket.__path("") } }
    return ends unless block_given?
    begin
      yield(*ends)
    ensure
      ends.each { |socket| socket.close unless socket.closed? }
    end
  end

  def self.socketpair(*args, &block) = pair(*args, &block)

  def __path(path)
    @path = path
  end

  def addr = ["AF_UNIX", @path]
end

class UNIXServer < UNIXSocket
  def self.new(path)
    server = __open(__mrbbc_sock(11, path))
    server.__path(path)
    server
  end

  def accept
    wait_readable until (fd = __accept)
    __connection(fd)
  end

  def accept_nonblock(exception: true)
    fd = __accept
    return __connection(fd) if fd
    raise IO::EAGAINWaitReadable, "Resource temporarily unavailable - accept(2) would block" if exception
    :wait_readable
  end

  def listen(_backlog) = 0

  def __connection(fd)
    socket = UNIXSocket.__open(fd)
    socket.__path(@path)
    socket
  end
end

class IPSocket < BasicSocket
end

class Socket < BasicSocket
  AF_UNSPEC = 0
  AF_INET = 2
  AF_INET6 = 10
  SOCK_STREAM = 1
  SOL_SOCKET = 1
  SO_REUSEADDR = 2
  SO_KEEPALIVE = 9
  IPPROTO_TCP = 6
  TCP_NODELAY = 1
  TCP_KEEPIDLE = 4
  TCP_KEEPINTVL = 5
  TCP_KEEPCNT = 6

  def self.tcp(host, port, local_host = nil, local_port = nil, connect_timeout: nil, resolv_timeout: nil, open_timeout: nil, fast_fallback: true)
    raise NotImplementedError, "a local address for a socket is not supported" if local_host || local_port
    last = nil
    socket = nil
    Addrinfo.getaddrinfo(host, port).each do |address|
      begin
        socket = address.connect(timeout: connect_timeout || open_timeout)
        break
      rescue SystemCallError => e
        last = e
      end
    end
    raise last unless socket
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end
end

class TCPSocket < IPSocket

  def self.open(host, port, local_host = nil, local_port = nil, connect_timeout: nil, open_timeout: nil)
    socket = __open(Socket.tcp(host, port, local_host, local_port, connect_timeout: connect_timeout || open_timeout).fileno)
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end

  def self.new(host, port, local_host = nil, local_port = nil, connect_timeout: nil, open_timeout: nil)
    self.open(host, port, local_host, local_port, connect_timeout: connect_timeout, open_timeout: open_timeout)
  end
end

# StringIO: an IO over a String (Logger, ActiveSupport::Gzip::Stream < StringIO, Marshal and cache coders). The runtime has none;
# this is the closed program's, in Ruby. Bytes and characters are both counted in characters of the String's own encoding
# (the byte-exact forms read the bytes), and one thread uses it.
class StringIO
  include Enumerable

  attr_accessor :lineno

  def self.open(*args)
    io = new(*args)
    return io unless block_given?
    begin
      yield io
    ensure
      io.close unless io.closed?
    end
  end

  def initialize(string = nil, mode = nil)
    @string = string.nil? ? +"" : string
    @mode = mode
    @pos = 0
    @lineno = 0
    @closed_read = false
    @closed_write = false
    @pos = @string.bytesize if mode.is_a?(String) && mode.start_with?("a")
    @string.replace("") if mode.is_a?(String) && mode.start_with?("w")
  end

  def string = @string

  def string=(value)
    @string = value
    @pos = 0
    @lineno = 0
    value
  end

  def pos = @pos
  alias tell pos

  def pos=(value)
    raise Errno::EINVAL, "Invalid argument" if value < 0
    @pos = value
  end

  def rewind
    @pos = 0
    @lineno = 0
    0
  end

  def seek(offset, whence = 0)
    case whence
    when 0, :SET then @pos = offset
    when 1, :CUR then @pos += offset
    when 2, :END then @pos = @string.bytesize + offset
    end
    0
  end

  def eof? = @pos >= @string.bytesize
  alias eof eof?

  def size = @string.bytesize
  alias length size

  def close
    @closed_read = @closed_write = true
    nil
  end

  def close_read
    @closed_read = true
    nil
  end

  def close_write
    @closed_write = true
    nil
  end

  def closed? = @closed_read && @closed_write
  def closed_read? = @closed_read
  def closed_write? = @closed_write
  def sync = true
  def sync=(value)
    value
  end
  def flush = self
  def fsync = 0
  def fileno = nil
  def tty? = false
  alias isatty tty?
  def binmode = self
  def set_encoding(*) = self
  def external_encoding = @string.encoding
  def internal_encoding = nil
  def pid = nil

  def read(length = nil, outbuf = nil)
    raise IOError, "not opened for reading" if @closed_read
    bytes = @string.bytesize
    if length.nil?
      data = @pos >= bytes ? +"" : @string.byteslice(@pos, bytes - @pos)
      @pos = bytes
    else
      return(length == 0 ? +"" : nil) if @pos >= bytes && length != 0
      data = @string.byteslice(@pos, length) || +""
      @pos += data.bytesize
      data = data.b
    end
    outbuf ? outbuf.replace(data) : data
  end

  def pread(length, offset)
    @string.byteslice(offset, length).b
  end

  def read_nonblock(length, outbuf = nil, exception: true)
    data = read(length, outbuf)
    raise EOFError, "end of file reached" if data.nil? && exception
    data
  end
  alias readpartial read_nonblock
  alias sysread read_nonblock

  def getc
    raise IOError, "not opened for reading" if @closed_read
    return nil if @pos >= @string.bytesize
    lead = @string.getbyte(@pos)
    width = @string.encoding == Encoding::UTF_8 ? (lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4) : 1
    ch = @string.byteslice(@pos, width).force_encoding(@string.encoding)
    @pos += ch.bytesize
    ch
  end

  def getbyte
    raise IOError, "not opened for reading" if @closed_read
    return nil if @pos >= @string.bytesize
    byte = @string.getbyte(@pos)
    @pos += 1
    byte
  end

  def readchar = getc || raise(EOFError, "end of file reached")
  def readbyte = getbyte || raise(EOFError, "end of file reached")

  def ungetc(char)
    return nil if char.nil?
    char = char.chr if char.is_a?(Integer)
    ungetbyte_string(char)
  end

  def ungetbyte(byte)
    return nil if byte.nil?
    ungetbyte_string(byte.is_a?(Integer) ? (byte & 0xff).chr : byte)
  end

  def each_char
    return to_enum(:each_char) unless block_given?
    while (ch = getc)
      yield ch
    end
    self
  end

  def each_byte
    return to_enum(:each_byte) unless block_given?
    while (byte = getbyte)
      yield byte
    end
    self
  end

  def gets(separator = $/, limit = nil, chomp: false)
    raise IOError, "not opened for reading" if @closed_read
    if separator.is_a?(Integer)
      limit = separator
      separator = $/
    end
    return nil if @pos >= @string.bytesize
    rest = @string.byteslice(@pos, @string.bytesize - @pos)
    if separator.nil?
      line = rest
    elsif separator.empty?
      stop = rest.index(/\n\n+/)
      line = stop ? rest[0, stop] + "\n\n" : rest
      consumed = stop ? rest[/\A.*?\n\n+/m].bytesize : rest.bytesize
    else
      stop = rest.index(separator)
      line = stop ? rest[0, stop + separator.length] : rest
    end
    line = line.byteslice(0, limit) if limit && limit >= 0 && line.bytesize > limit
    @pos += consumed || line.bytesize
    @lineno += 1
    line = line.chomp(separator) if chomp && separator && !separator.empty?
    line
  end

  def readline(separator = $/, limit = nil, chomp: false) = gets(separator, limit, chomp: chomp) || raise(EOFError, "end of file reached")

  def each_line(separator = $/, limit = nil, chomp: false)
    return to_enum(:each_line, separator, limit, chomp: chomp) unless block_given?
    while (line = gets(separator, limit, chomp: chomp))
      yield line
    end
    self
  end
  alias each each_line

  def readlines(separator = $/, limit = nil, chomp: false)
    lines = []
    while (line = gets(separator, limit, chomp: chomp))
      lines << line
    end
    lines
  end

  def write(*objects)
    raise IOError, "not opened for writing" if @closed_write
    total = 0
    objects.each do |object|
      data = object.to_s
      next if data.empty?
      @pos = @string.bytesize if @mode.is_a?(String) && @mode.start_with?("a")
      bytes = @string.bytesize
      if @pos >= bytes
        @string << ("\0" * (@pos - bytes)) if @pos > bytes
        @string << data
      else
        head = @string.byteslice(0, @pos)
        tail = @string.byteslice(@pos + data.bytesize, bytes) || +""
        @string.replace(head + data + tail)
      end
      @pos += data.bytesize
      total += data.bytesize
    end
    total
  end
  alias syswrite write
  alias write_nonblock write

  def <<(object)
    write(object)
    self
  end

  def print(*objects)
    objects.each { |object| write(object.to_s) }
    nil
  end

  def printf(format, *args)
    write(format % args)
    nil
  end

  def putc(object)
    write(object.is_a?(Integer) ? (object & 0xff).chr : object.to_s[0])
    object
  end

  def puts(*objects)
    write("\n") if objects.empty?
    objects.each do |object|
      if object.is_a?(Array)
        object.flatten.each { |item| puts(item) }
      else
        line = object.to_s
        write(line)
        write("\n") unless line.end_with?("\n")
      end
    end
    nil
  end

  def truncate(length)
    if length < @string.bytesize
      @string.replace(@string.byteslice(0, length))
    else
      @string << ("\0" * (length - @string.bytesize))
    end
    0
  end

  def reopen(string = +"", mode = nil)
    initialize(string, mode)
    self
  end

  def inspect = "#<StringIO:0x#{object_id.to_s(16)}>"

  private

  def ungetbyte_string(text)
    text = text.to_s
    if @pos >= text.bytesize
      @pos -= text.bytesize
      @string.replace(@string.byteslice(0, @pos) + text + (@string.byteslice(@pos + text.bytesize, @string.bytesize) || +""))
    else
      @string.replace(text + @string.byteslice(@pos, @string.bytesize))
      @pos = 0
    end
    nil
  end
end

# Timeout (timeout.rb is left out of the sources: it needs a watcher Thread, a Mutex and a ConditionVariable). No thread is
# interrupted while it runs, so the limit is enforced only where the block waits once the program has made a thread
# (Thread.__park); otherwise the block runs to its end.
module Timeout
  VERSION = "0.6.1"

  class ExitException < Exception; end

  class Error < RuntimeError
    def self.handle_timeout(message) = raise(self, message)
  end

  def self.timeout(sec, klass = nil, message = nil, &block)
    return yield(sec) if sec.nil? || sec == 0
    raise ArgumentError, "Timeout sec must be a non-negative number" if sec.is_a?(Numeric) && sec < 0
    thread = Thread.current
    outer = thread.__limit
    mine = Thread.__now + sec
    return yield(sec) if outer && outer <= mine
    begin
      thread.__limit = mine
      yield(sec)
    rescue ExitException
      raise(klass || Error, message || "execution expired")
    ensure
      thread.__limit = outer
    end
  end

  def timeout(*args, &block) = Timeout.timeout(*args, &block)
  private :timeout
end

# LoadError of a feature the CRuby run that made the source list could not load (MRBBC_MISSING_FEATURES, which
# scripts/mrbbc-gem-sources.rb writes): `require` raises it for those names, as CRuby did
class ScriptError < Exception; end unless defined?(ScriptError)
class LoadError < ScriptError
  def path = message.sub("cannot load such file -- ", "")
end

# SignalException.new(2), .new("INT"), .new(:SIGINT) or .new(2, "text"), and Interrupt
class SignalException < Exception
  attr_reader :signo

  def initialize(signal, text = nil)
    if signal.is_a?(Integer)
      name = Signal.signame(signal)
      raise ArgumentError, "invalid signal number (#{signal})" if signal < 0 || signal > 64
      @signo = signal
      super(text || (name ? "SIG#{name}" : "SIG#{signal}"))
    else
      name = signal.to_s.delete_prefix("SIG")
      @signo = Signal.list[name]
      raise ArgumentError, "unsupported signal 'SIG#{name}'" unless @signo
      super("SIG#{name}")
    end
  end

  def signm = message
end

class Interrupt < SignalException
  def initialize(text = "Interrupt") = super(2, text)
end

class Thread::Backtrace; end

# (a closed program has no source to parse at run time: nothing raises it, but ActiveSupport's SyntaxErrorProxy delegates to one)
class SyntaxError < ScriptError; end

# ConditionVariable: wait gives the lock back while the other threads run (Thread.__park). When no thread can signal it, a wait
# returns at once (concurrent-ruby's lockable objects create one)
class ConditionVariable
  def wait(mutex, timeout = nil)
    return self if Thread.list.size < 2
    count = __mrbbc_thread(2, mutex)
    begin
      Thread.__park(timeout, nil, false, self) ? self : nil
    ensure
      __mrbbc_thread(3, mutex, count)
    end
  end

  def signal
    Thread.__wake(self, false) if Thread.list.size > 1
    self
  end

  def broadcast
    Thread.__wake(self, true) if Thread.list.size > 1
    self
  end

  def marshal_dump = raise(TypeError, "can't dump #{self.class}")
end

# monitor.rb's conditions (it is left out: the runtime has Monitor and MonitorMixin), over the ConditionVariable above
class MonitorMixin::ConditionVariable
  def initialize(monitor)
    @monitor = monitor
    @cond = ::ConditionVariable.new
  end

  def wait(timeout = nil)
    __check
    alone = Thread.list.size < 2
    woken = @cond.wait(@monitor, timeout)
    alone ? timeout.nil? : !woken.nil? # (a wait with a timeout that no other thread can end ends by it)
  end

  # (no other thread can change what the block sees, so a wait that has to wait once waits for ever, which CRuby reports as this)
  def wait_while
    while yield
      __deadlock if Thread.list.size < 2
      wait
    end
  end

  def wait_until
    until yield
      __deadlock if Thread.list.size < 2
      wait
    end
  end

  def signal
    __check
    @cond.signal
  end

  def broadcast
    __check
    @cond.broadcast
  end

  private

  def __check
    raise ThreadError, "current fiber not owner" unless @monitor.mon_locked?
  end

  def __deadlock = raise(ThreadError, "No live threads left. Deadlock?")
end
MonitorMixin.module_eval do
  def new_cond = MonitorMixin::ConditionVariable.new(self)
end
Monitor.class_eval do
  def new_cond = MonitorMixin::ConditionVariable.new(self)
end

# Gem: rubygems itself is not in a closed program; the list has rubygems/version.rb (Gem::Version) after the prelude, which
# gems compare versions with at load (`Gem::Version.new(JSON::VERSION) >= Gem::Version.new("2.15.2")`)
# (Discourse's list has requirement.rb, platform.rb and dependency.rb too; the methods are the parts of rubygems.rb those files
# and the gems ask at load: a closed program has no gem directories, and of the gemspecs only what scripts/discourse-world-sources.rb
# --gem-specs writes down: Gem::Specification.closed for each gem of the bundle)
module Gem
  def self.target_rbconfig = RbConfig::CONFIG
  def self.loaded_specs = (@loaded_specs ||= {})
  def self.path = (@path ||= [])
  def self.default_dir = ""
  # (the gems the program was built from; "" when it has none)
  def self.dir = (@dir ||= ENV["GEM_HOME"] || @loaded_specs&.each_value&.first&.full_gem_path.to_s.sub(%r{/(?:bundler/)?gems/[^/]*\z}, ""))
  def self.discover_gems_on_require = false
  def self.find_files(_glob, _check_load_path = true) = []

  class Specification
    attr_reader :name, :full_gem_path, :require_paths

    def self.closed(name, version, full_gem_path, require_paths)
      Gem.loaded_specs[name] = new(name, version, full_gem_path, require_paths)
    end

    def self.find_by_name(name, *requirements)
      spec = Gem.loaded_specs[name]
      ok = spec && requirements.flatten.all? { |r| Gem::Requirement.create(r).satisfied_by?(spec.version) }
      ok ? spec : raise(Gem::MissingSpecError.new(name, Gem::Requirement.create(requirements)))
    end

    def initialize(name, version, full_gem_path, require_paths)
      @name = name
      @number = version
      @full_gem_path = full_gem_path
      @require_paths = require_paths
    end

    def version = (@version ||= Gem::Version.new(@number))
    def gem_dir = @full_gem_path
    def full_name = "#{@name}-#{@number}"
    def full_require_paths = @require_paths.map { |path| File.join(@full_gem_path, path) }
  end
end

# Marshal (CRuby's marshal.c, format 4.8): the bytes that CRuby writes and reads. The classes and the instance variables that a load names
# are looked up at run time, on the dynamic path (const_get, instance_variable_set), and what it allocates runs no initialize, as in CRuby.
# Not dumped: an Encoding, a Random, the locations of a raised exception, and an extended module that has no method of its own.
module Marshal
  MAJOR_VERSION = 4
  MINOR_VERSION = 8

  def self.dump(object, io = nil, limit = nil)
    if io.nil? || Integer === io
      limit = io unless io.nil?
      io = nil
    elsif !io.respond_to?(:write)
      raise TypeError, "instance of IO needed"
    end
    bytes = Dumper.new.dump(object, limit || -1)
    return bytes if io.nil?

    io.binmode if io.respond_to?(:binmode)
    io.write(bytes)
    io
  end

  def self.load(source, proc = nil, freeze: false)
    if source.respond_to?(:to_str)
      source = source.to_str
    elsif source.respond_to?(:getbyte) && source.respond_to?(:read)
      return Loader.new(nil, source, proc, freeze).load
    else
      raise TypeError, "instance of IO needed"
    end
    Loader.new(source, nil, proc, freeze).load
  end

  class << self
    alias restore load
  end

  # (included nowhere: a closed program may define none of these names, and a send of a name that no method has does not lower)
  module Hooks
    def marshal_dump = nil
    def marshal_load(value) = value
    def _dump(limit) = limit
    def _load(text) = text
  end

  class Dumper
    def initialize
      @out = "".b
      @symbols = {}
      @objects = {}.compare_by_identity
      @count = 0
      @shared = {}
    end

    def dump(object, limit)
      @out << 4 << 8
      write(object, limit)
      @out
    end

    private

    def long(n)
      if n == 0 then @out << 0
      elsif n > 0 && n < 123 then @out << n + 5
      elsif n < 0 && n > -124 then @out << ((n - 5) & 255)
      else
        bytes = []
        rest = n
        until rest == 0 || rest == -1
          bytes << (rest & 255)
          rest >>= 8
        end
        @out << (n < 0 ? 256 - bytes.size : bytes.size)
        bytes.each { |b| @out << b }
      end
    end

    def bytes(string)
      long(string.bytesize)
      @out << string.b
    end

    def symbol(sym)
      index = @symbols[sym]
      if index
        @out << ";"
        return long(index)
      end
      text = sym.name
      @symbols[sym] = @symbols.size
      wide = !text.ascii_only? && text.encoding != Encoding::BINARY
      @out << "I" if wide
      @out << ":"
      bytes(text)
      return unless wide

      long(1)
      encoding(text, -1)
    end

    # (a name String that CRuby has one of: an encoding's, a time zone's)
    def shared(text) = (@shared[text] ||= text.dup)

    def encoding(string, limit)
      case string.encoding
      when Encoding::UTF_8
        symbol(:E)
        @out << "T"
      when Encoding::US_ASCII
        symbol(:E)
        @out << "F"
      else
        symbol(:encoding)
        write(shared(string.encoding.to_s.b), limit)
      end
    end

    def class_name(klass)
      name = klass.name
      raise TypeError, "can't dump anonymous #{Class === klass ? "class" : "module"} #{klass.inspect}" if name.nil?

      name
    end

    def entry(object)
      @objects[object] = @count
      @count += 1
    end

    def extensions(object)
      return if object.singleton_methods.empty?
      raise TypeError, "singleton can't be dumped" unless object.singleton_methods(false).empty?

      (object.singleton_class.ancestors - object.class.ancestors).each do |mod|
        next if Class === mod

        @out << "e"
        symbol(class_name(mod).to_sym)
      end
    end

    def head(object, type)
      extensions(object)
      @out << type
      symbol(class_name(object.class).to_sym)
    end

    def ivars(object, names, limit)
      names.each do |name|
        symbol(name)
        write(object.instance_variable_get(name), limit)
      end
    end

    # an object of a core type: its bytes between I and the variables, a String's or a Regexp's encoding among them
    def core(object, base, limit, text = nil)
      names = object.frozen? && object.instance_of?(base) ? [] : object.instance_variables
      encoded = text && text.encoding != Encoding::BINARY
      @out << "I" if encoded || !names.empty?
      extensions(object) unless object.instance_of?(base)
      unless object.instance_of?(base)
        @out << "C"
        symbol(class_name(object.class).to_sym)
      end
      yield
      return unless encoded || !names.empty?

      long(names.size + (encoded ? 1 : 0))
      encoding(text, limit) if encoded
      ivars(object, names, limit)
    end

    def integer(n)
      return (@out << "i"; long(n)) if n >= -0x40000000 && n < 0x40000000

      @count += 1 if n >= -(1 << 62) && n < (1 << 62)
      entry(n) unless n >= -(1 << 62) && n < (1 << 62)
      @out << "l" << (n < 0 ? "-" : "+")
      n = n.abs
      shorts = []
      while n > 0
        shorts << (n & 0xffff)
        n >>= 16
      end
      long(shorts.size)
      shorts.each { |s| @out << (s & 255) << (s >> 8) }
    end

    def float(f)
      return "nan" if f.nan?
      return f > 0 ? "inf" : "-inf" if f.infinite?

      text = f.to_s
      sign = text.start_with?("-") ? "-" : ""
      number, exponent = text.delete_prefix("-").split("e")
      whole, part = number.split(".")
      digits = whole + part
      point = whole.size + exponent.to_i
      stripped = digits.sub(/\A0+/, "")
      point -= digits.size - stripped.size
      digits = stripped.sub(/0+\z/, "")
      return sign + "0" if digits.empty?

      if point < -3 || point > digits.size
        sign + digits[0] + (digits.size > 1 ? "." + digits[1..] : "") + "e#{point - 1}"
      elsif point > 0
        sign + digits[0, point] + (digits.size > point ? "." + digits[point..] : "")
      else
        sign + "0." + "0" * -point + digits
      end
    end

    def time(t, limit)
      utc = t.getutc
      year = utc.year - 1900
      raise ArgumentError, "year too big to marshal: #{utc.year} UTC" unless year.between?(0, 0xffff)

      high = 1 << 31 | (t.utc? ? 1 << 30 : 0) | year << 14 | (utc.month - 1) << 10 | utc.day << 5 | utc.hour
      low = utc.min << 26 | utc.sec << 20 | utc.usec
      nano = utc.nsec % 1000
      extra = []
      extra << [:offset, t.utc_offset] unless t.utc?
      if nano != 0
        digits = [(nano / 100) << 4 | nano / 10 % 10, (nano % 10) << 4]
        digits.pop if digits[1] == 0
        extra << [:nano_num, nano] << [:nano_den, 1] << [:submicro, digits.pack("C*")]
      end
      zone = t.zone
      extra << [:zone, zone && shared(zone.dup.force_encoding(zone.ascii_only? ? "US-ASCII" : "UTF-8"))]
      names = t.instance_variables
      @out << "I"
      head(t, "u")
      bytes([high, low].pack("VV"))
      long(names.size + extra.size)
      ivars(t, names, limit)
      extra.each do |name, value|
        symbol(name)
        write(value, limit)
      end
      entry(t)
    end

    def plain(object, limit)
      extra =
        case object
        when Range then [[:excl, object.exclude_end?], [:begin, object.begin], [:end, object.end]]
        when Exception
          more = [[:mesg, object.message.equal?(object.class.name) ? nil : object.message], [:bt, object.backtrace]]
          more << [:name, object.name] if NameError === object
          more
        else []
        end
      names = object.instance_variables
      head(object, "o")
      long(names.size + extra.size)
      extra.each do |name, value|
        symbol(name)
        write(value, limit)
      end
      ivars(object, names, limit)
    end

    def set(object, limit)
      names = object.instance_variables
      head(object, "o")
      long(names.size + 1)
      symbol(:@hash)
      @out << "}"
      @count += 1
      long(object.size)
      object.each do |value|
        write(value, limit)
        @out << "T"
      end
      @out << "F"
      ivars(object, names, limit)
    end

    def struct(object, limit)
      names = object.frozen? ? [] : object.instance_variables
      members = object.to_h
      @out << "I" unless names.empty?
      head(object, "S")
      long(members.size)
      members.each do |name, value|
        symbol(name)
        write(value, limit)
      end
      return if names.empty?

      long(names.size)
      ivars(object, names, limit)
    end

    def hash(object, limit)
      raise TypeError, "can't dump hash with default proc" if object.default_proc

      if object.compare_by_identity?
        @out << "C"
        symbol(:Hash)
      end
      default = object.default
      @out << (default.nil? ? "{" : "}")
      long(object.size)
      object.each_pair do |key, value|
        write(key, limit)
        write(value, limit)
      end
      write(default, limit) unless default.nil?
    end

    def write(object, limit)
      raise ArgumentError, "exceed depth limit" if limit == 0

      case object
      when nil then return @out << "0"
      when true then return @out << "T"
      when false then return @out << "F"
      when Symbol then return symbol(object)
      when Integer
        return integer(object) if object >= -0x40000000 && object < (1 << 62)
      end
      index = @objects[object]
      if index
        @out << "@"
        return long(index)
      end
      return integer(object) if Integer === object

      limit -= 1
      if Float === object
        entry(object)
        @out << "f"
        return bytes(float(object))
      end
      if object.respond_to?(:marshal_dump, true)
        entry(object)
        value = object.__send__(:marshal_dump)
        head(object, "U")
        return write(value, limit)
      end
      return time(object, limit) if Time === object

      if object.respond_to?(:_dump, true)
        value = object.__send__(:_dump, limit)
        raise TypeError, "_dump() must return string" unless String === value

        names = value.instance_variables
        encoded = value.encoding != Encoding::BINARY
        @out << "I" if encoded || !names.empty?
        head(object, "u")
        bytes(value)
        if encoded || !names.empty?
          long(names.size + (encoded ? 1 : 0))
          encoding(value, limit) if encoded
          ivars(value, names, limit)
        end
        return entry(object)
      end
      entry(object)
      case object
      when String
        core(object, String, limit, object) do
          @out << '"'
          bytes(object)
        end
      when Array
        core(object, Array, limit) do
          @out << "["
          long(object.size)
          object.each { |value| write(value, limit) }
        end
      when Hash
        core(object, Hash, limit) { hash(object, limit) }
      when Regexp
        source = object.source
        source = source.dup.force_encoding("US-ASCII") if source.ascii_only? && object.options & 16 == 0
        core(object, Regexp, limit, source) do
          @out << "/"
          bytes(source)
          @out << (source.ascii_only? ? object.options : object.options | 16)
        end
      when Class, Module
        raise TypeError, "singleton class can't be dumped" if Class === object && object.singleton_class?

        name = class_name(object)
        @out << (Class === object ? "c" : "m")
        bytes(name)
      when Rational, Complex
        @out << "U"
        symbol(object.class.name.to_sym)
        write(Rational === object ? [object.numerator, object.denominator] : [object.real, object.imaginary], limit)
      when Struct, Data then struct(object, limit)
      when Set then set(object, limit)
      when IO, MatchData then raise TypeError, "can't dump #{class_name(object.class)}"
      when Proc, Method, UnboundMethod, Thread, Thread::Mutex, Thread::Queue, ConditionVariable, Enumerator, Encoding, Random, Binding, Fiber
        raise TypeError, "no _dump_data is defined for class #{class_name(object.class)}"
      else plain(object, limit)
      end
    end
  end

  class Loader
    def initialize(source, io, proc, freeze)
      @source = source
      @io = io
      @at = 0
      @proc = proc
      @freeze = freeze
      @symbols = []
      @objects = []
    end

    def load
      major = byte
      minor = byte
      if major != MAJOR_VERSION || minor > MINOR_VERSION
        raise TypeError, "incompatible marshal file format (can't be read)\n\tformat version 4.8 required; #{major}.#{minor} given"
      end
      read
    end

    private

    def short = raise(ArgumentError, "marshal data too short")

    def byte
      return @io.getbyte || raise(EOFError, "end of file reached") if @io

      b = @source.getbyte(@at) || short
      @at += 1
      b
    end

    def take(count)
      return "".b if count == 0

      if @io
        text = @io.read(count)
        short if text.nil? || text.bytesize < count
        return text.b
      end
      short if @at + count > @source.bytesize
      text = @source.byteslice(@at, count).b
      @at += count
      text
    end

    def long
      c = byte
      c -= 256 if c > 127
      return 0 if c == 0
      return c - 5 if c > 4
      return c + 5 if c < -4

      n = c > 0 ? 0 : -1 << (8 * -c)
      c.abs.times { |i| n |= byte << (8 * i) }
      n
    end

    def bytes = take(long)

    def symbol
      case type = byte
      when 0x49 # I
        raise ArgumentError, "dump format error for symbol(0x#{type.to_s(16)})" unless byte == 0x3a

        new_symbol(true)
      when 0x3a then new_symbol(false)
      when 0x3b then symbol_link
      else raise ArgumentError, "dump format error for symbol(0x#{type.to_s(16)})"
      end
    end

    def symbol_link
      index = long
      raise ArgumentError, "bad symbol" if index < 0 || index >= @symbols.size

      @symbols[index]
    end

    def new_symbol(ivars)
      text = bytes
      index = @symbols.size
      @symbols << nil
      if ivars
        long.times { encode(text, symbol, read_plain) }
      elsif text.ascii_only?
        text.force_encoding("US-ASCII")
      end
      @symbols[index] = text.to_sym
    end

    def encode(text, name, value)
      if name == :E then text.force_encoding(value ? "UTF-8" : "US-ASCII")
      elsif name == :encoding then text.force_encoding(value)
      else return false
      end
      true
    end

    def constant(name)
      path = name.to_s
      done = nil
      path.split("::").inject(Object) do |scope, part|
        done = done ? "#{done}::#{part}" : part
        begin
          scope.const_get(part)
        rescue NameError
          raise ArgumentError, "undefined class/module #{done}"
        end
      end
    end

    def class_of(name)
      klass = constant(name)
      raise ArgumentError, "#{name} does not refer to class" unless Class === klass

      klass
    end

    def ivars_to(object)
      long.times do
        name = symbol
        value = read
        next if String === object && encode(object, name, value)

        object.instance_variable_set(name, value)
      end
    end

    def slot
      @objects << nil
      @objects.size - 1
    end

    # (without the proc or the freezing: the value of an encoding)
    def read_plain
      proc = @proc
      freeze = @freeze
      @proc = nil
      @freeze = false
      read
    ensure
      @proc = proc
      @freeze = freeze
    end

    def done(value, partial, index = nil)
      return value if partial

      value = value.freeze if @freeze && !(Module === value)
      value = @proc.call(value) if @proc
      @objects[index] = value if index
      value
    end

    def read(partial = false, ivars = nil, klass = nil, modules = nil)
      type = byte
      case type
      when 0x30 then done(nil, false)
      when 0x54 then done(true, false)
      when 0x46 then done(false, false)
      when 0x69 then done(long, false)
      when 0x3a
        value = new_symbol(ivars && ivars[0])
        ivars[0] = false if ivars
        done(value, partial)
      when 0x3b then done(symbol_link, partial)
      when 0x40
        index = long
        raise ArgumentError, "dump format error (unlinked)" if index < 0 || index >= @objects.size

        value = @objects[index]
        @proc ? @proc.call(value) : value
      when 0x49
        more = [true]
        index = @objects.size
        value = read(true, more, klass, modules)
        ivars_to(value) if more[0]
        done(value, partial, Symbol === value || index >= @objects.size ? nil : more[1] || index)
      when 0x65
        name = symbol
        mod = constant(name)
        raise ArgumentError, "#{name} does not refer to module" unless Module === mod && !(Class === mod)

        read(partial, ivars, klass, (modules || []) << mod)
      when 0x43 then read(partial, ivars, class_of(symbol), modules)
      else
        index = type == 0x75 ? nil : slot
        value = value_of(type, index, ivars, klass, modules)
        if index.nil?
          index = slot
          ivars[1] = index if ivars
        end
        @objects[index] = value
        done(value, partial, index)
      end
    end

    def extended(value, modules)
      modules&.reverse_each { |mod| value.extend(mod) }
      value
    end

    # The content of a String, an Array or a Hash goes in by the core's own methods: a subclass's `replace`, `<<` or `[]=`
    # does not run (ActiveSupport::SafeBuffer#replace escapes).
    def value_of(type, index, ivars, klass, modules)
      case type
      when 0x22
        value = bytes
        value = klass.allocate.__core__replace(value) if klass
        extended(value, modules)
      when 0x66 then to_float(bytes)
      when 0x6c
        negative = byte == 0x2d
        n = 0
        (long * 2).times { |i| n |= byte << (8 * i) }
        negative ? -n : n
      when 0x5b
        value = klass ? klass.allocate : []
        @objects[index] = extended(value, modules)
        long.times { value.__core__push(read) }
        value
      when 0x7b, 0x7d
        value = klass && klass != Hash ? klass.allocate : {}
        value.compare_by_identity if klass == Hash
        @objects[index] = extended(value, modules)
        long.times do
          key = read
          value.__core__store(key, read)
        end
        value.default = read if type == 0x7d
        value
      when 0x2f
        source = bytes
        options = byte
        if ivars && ivars[0]
          ivars_to(source)
          ivars[0] = false
        end
        (klass || Regexp).new(source, options)
      when 0x63, 0x6d, 0x4d
        name = bytes
        value = constant(name)
        raise ArgumentError, "#{name} does not refer to class" if type == 0x63 && !(Class === value)
        raise ArgumentError, "#{name} does not refer to module" if type == 0x6d && Class === value

        value
      when 0x53 then read_struct(index, class_of(symbol), modules)
      when 0x6f then read_object(index, class_of(symbol), modules)
      when 0x55
        name = symbol
        if name == :Rational || name == :Complex
          one, other = read_plain
          return name == :Rational ? Rational(one, other) : Complex(one, other)
        end

        value = extended(class_of(name).allocate, modules)
        raise TypeError, "instance of #{name} needs to have method 'marshal_load'" unless value.respond_to?(:marshal_load, true)

        @objects[index] = value
        value.__send__(:marshal_load, read)
        value
      when 0x75
        name = symbol
        data = bytes
        return read_time(data, ivars) if name == :Time

        klass = class_of(name)
        if ivars && ivars[0]
          ivars_to(data)
          ivars[0] = false
        end
        raise TypeError, "class #{name} needs to have method '_load'" unless klass.respond_to?(:_load, true)

        klass.__send__(:_load, data)
      else raise ArgumentError, "dump format error(0x#{type.to_s(16)})"
      end
    end

    def to_float(text)
      case text
      when "nan" then Float::NAN
      when "inf" then Float::INFINITY
      when "-inf" then -Float::INFINITY
      else text.to_f
      end
    end

    def read_struct(index, klass, modules)
      values = {}
      if klass < Data
        long.times do
          name = symbol
          values[name] = read
        end
        return extended(klass.new(**values), modules)
      end
      value = extended(klass.allocate, modules)
      @objects[index] = value
      count = long
      raise TypeError, "struct #{klass} not compatible (struct size differs)" if count != klass.members.size

      klass.members.each do |member|
        name = symbol
        raise TypeError, "struct #{klass} not compatible (:#{name} for :#{member})" if name != member

        value[member] = read
      end
      value
    end

    def read_object(index, klass, modules)
      if klass == Range
        parts = {}
        long.times do
          name = symbol
          parts[name] = read
        end
        return Range.new(parts[:begin], parts[:end], parts[:excl])
      end
      value = extended(klass.allocate, modules)
      @objects[index] = value
      return read_exception(value) if Exception === value

      long.times do
        name = symbol
        if name == :@hash && Set === value
          read_plain.each_key { |key| value.add(key) }
        else
          value.instance_variable_set(name, read)
        end
      end
      value
    end

    def read_exception(value)
      trace = nil
      names = {}
      long.times do
        name = symbol
        part = read
        case name
        when :mesg then value = value.exception(part) unless part.nil?
        when :bt then trace = part
        else names[name] = part if name.start_with?("@")
        end
      end
      names.each_pair { |name, part| value.instance_variable_set(name, part) }
      value.set_backtrace(trace)
      value
    end

    def read_time(data, ivars)
      more = {}
      if ivars && ivars[0]
        long.times do
          name = symbol
          more[name] = read_plain
        end
        ivars[0] = false
      end
      high, low = data.unpack("VV")
      nano = (low & 0xfffff) * 1000 + (more[:nano_num] || 0) / (more[:nano_den] || 1)
      utc = Time.utc((high >> 14 & 0xffff) + 1900, (high >> 10 & 15) + 1, high >> 5 & 31, high & 31, low >> 26 & 63, low >> 20 & 63)
      time = Time.at(utc.to_i, nano, :nsec)
      if high >> 30 & 1 == 1 then time = time.utc
      elsif more[:offset] then time = time.localtime(more[:offset]) unless time.utc_offset == more[:offset] && time.zone == more[:zone]
      end
      more.each_pair { |name, value| time.instance_variable_set(name, value) if name.start_with?("@") }
      time
    end
  end
  private_constant :Hooks, :Dumper, :Loader
end

# OpenSSL: the runtime has no libcrypto. The constants a gem names at load exist (ActiveSupport::MessageEncryptor rescues
# OpenSSL::Cipher::CipherError, KeyGenerator reads OpenSSL::Digest), and any use of a cipher, a digest or an HMAC raises
# NotImplementedError
# STAND-IN openssl (scripts/mrbbc-cx-ext.rb --prepare leaves it out of the prelude of a build that links the extension)
module OpenSSL
  class OpenSSLError < StandardError; end

  class Cipher
    class CipherError < OpenSSLError; end

    def self.new(*) = raise(NotImplementedError, "OpenSSL::Cipher is not in a closed program")
  end

  class Digest
    def self.new(*) = raise(NotImplementedError, "OpenSSL::Digest is not in a closed program")
  end

  class HMAC
    def self.new(*) = raise(NotImplementedError, "OpenSSL::HMAC is not in a closed program")
  end

  module PKCS5
    def self.pbkdf2_hmac(*) = raise(NotImplementedError, "OpenSSL::PKCS5 is not in a closed program")
  end

  VERSION = "0.0.0"
  OPENSSL_VERSION = "closed program"
end
# END STAND-IN

# __super__NAME: the core method NAME for a program's subclass, module or alias that reaches it: `super` in HashWithIndifferentAccess#key?,
# `alias_method :regular_update, :update`. The lookup of a super and of an alias takes it when the program's own chain has no method
# of the name (mrbbc_find_super, mrbbc_alias). __core__NAME(...) is a call of the runtime's own NAME that skips the program's methods
# of that name (CoreCall in tools/mrbbc/mrb_lower_passes.hpp). An operator is op_ and a word (core_word in mrbrt.c). The
# method lists (instance_methods, methods) leave the names out.
class Hash
  def __super__op_aref(arg); me = self; me.__core__op_aref(arg); end
  def __super__key?(arg); me = self; me.__core__key?(arg); end
  def __super__has_key?(arg); me = self; me.__core__has_key?(arg); end
  def __super__include?(arg); me = self; me.__core__include?(arg); end
  def __super__member?(arg); me = self; me.__core__member?(arg); end
  def __super__key(arg); me = self; me.__core__key(arg); end
  def __super__op_eq(arg); me = self; me.__core__op_eq(arg); end
  def __super__eql?(arg); me = self; me.__core__eql?(arg); end
  def __super__op_aset(key, value); me = self; me.__core__op_aset(key, value); end
  def __super__fetch(key, *rest, &block); me = self
    raise ArgumentError, "wrong number of arguments (given #{rest.size + 1}, expected 1..2)" if rest.size > 1
    return me.__core__fetch(key, &block) if block
    rest.empty? ? me.__core__fetch(key) : me.__core__fetch(key, rest[0])
  end
  def __super__delete(key, &block); me = self; block && !me.__core__key?(key) ? block.call(key) : me.__core__delete(key); end
  def __super__dig(key, *rest); me = self; found = me.__core__op_aref(key); rest.empty? || found.nil? ? found : found.dig(*rest); end
  def __super__default(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    missing = me.__core__default_proc
    return me.__core__default unless missing
    args.empty? ? nil : missing.call(me, args[0])
  end
  def __super__default=(value); me = self; me.__core__default = value; end
  def __super__values_at(*keys); me = self; keys.map { |key| me.__core__op_aref(key) }; end
  def __super__update(*others, &block); me = self
    others.each do |other|
      block ? me.__core__merge!(other, &block) : me.__core__merge!(other)
    end
    me
  end
  def __super__merge!(*others, &block); me = self
    others.each do |other|
      block ? me.__core__merge!(other, &block) : me.__core__merge!(other)
    end
    me
  end
  def __super__merge(*others, &block); me = self
    copy = me.__core__dup
    others.each do |other|
      block ? copy.__core__merge!(other, &block) : copy.__core__merge!(other)
    end
    copy
  end
  def __super__each(&block); me = self; return me.to_enum(:each) unless block; me.__core__each(&block); end
  def __super__each_pair(&block); me = self; return me.to_enum(:each_pair) unless block; me.__core__each_pair(&block); end
  def __super__each_key(&block); me = self; return me.to_enum(:each_key) unless block; me.__core__each_key(&block); end
  def __super__each_value(&block); me = self; return me.to_enum(:each_value) unless block; me.__core__each_value(&block); end
  def __super__select(&block); me = self; return me.to_enum(:select) unless block; me.__core__select(&block); end
  def __super__filter(&block); me = self; return me.to_enum(:filter) unless block; me.__core__filter(&block); end
  def __super__reject(&block); me = self; return me.to_enum(:reject) unless block; me.__core__reject(&block); end
  def __super__select!(&block); me = self; return me.to_enum(:select!) unless block; me.__core__select!(&block); end
  def __super__filter!(&block); me = self; return me.to_enum(:filter!) unless block; me.__core__filter!(&block); end
  def __super__keep_if(&block); me = self; return me.to_enum(:keep_if) unless block; me.__core__keep_if(&block); end
  def __super__delete_if(&block); me = self; return me.to_enum(:delete_if) unless block; me.__core__delete_if(&block); end
  def __super__transform_values(&block); me = self; return me.to_enum(:transform_values) unless block; me.__core__transform_values(&block); end
  def __super__transform_keys(names = nil, &block); me = self
    copy = {}
    me.__core__each_pair { |key, value| copy[names&.key?(key) ? names[key] : (block ? block.call(key) : key)] = value }
    copy
  end
  def __super__slice(*keys); me = self; found = {}; keys.each { |key| found[key] = me.__core__op_aref(key) if me.__core__key?(key) }; found; end
  def __super__except(*keys); me = self
    copy = {}
    me.__core__each_pair { |key, value| copy[key] = value }
    keys.each { |key| copy.delete(key) }
    copy
  end
  def __super__default_proc; me = self; me.__core__default_proc; end
  def __super__to_a; me = self; me.__core__to_a; end
  def __super__to_s; me = self; me.__core__to_s; end
  def __super__inspect; me = self; me.__core__inspect; end
  def __super__hash; me = self; me.__core__hash; end
  def __super__size; me = self; me.__core__size; end
  def __super__length; me = self; me.__core__length; end
  def __super__empty?; me = self; me.__core__empty?; end
  def __super__keys; me = self; me.__core__keys; end
  def __super__values; me = self; me.__core__values; end
  def __super__clear; me = self; me.__core__clear; end
  def __super__dup; me = self; me.__core__dup; end
  def __super__clone; me = self; me.__core__clone; end
  def __super__freeze; me = self; me.__core__freeze; end
  def __super__invert; me = self; me.__core__invert; end
  def __super__compact; me = self; me.__core__compact; end
  def __super__flatten(depth = 1) = to_a.flatten(depth)
  def __super__to_hash; me = self; me.__core__to_hash; end
  def __super__compare_by_identity; me = self; me.__core__compare_by_identity; end
  def __super__any?(&block); me = self; block ? me.__core__any?(&block) : me.__core__any?; end
  def __super__map(&block); me = self; return me.to_enum(:map) unless block; me.__core__map(&block); end
  def __super__partition(&block); me = self; return me.to_enum(:partition) unless block; me.__core__partition(&block); end
  def __super__find(&block); me = self; return me.to_enum(:find) unless block; me.__core__find(&block); end
  def __super__min_by(count = nil, &block); me = self
    return count ? me.to_enum(:min_by, count) : me.to_enum(:min_by) unless block

    count ? me.__core__min_by(count, &block) : me.__core__min_by(&block)
  end
  def __super__max_by(count = nil, &block); me = self
    return count ? me.to_enum(:max_by, count) : me.to_enum(:max_by) unless block

    count ? me.__core__max_by(count, &block) : me.__core__max_by(&block)
  end
  def __super__sum(init = 0, &block); me = self; me.to_a.sum(init, &block); end
  def __super__find_all(&block); me = self; return me.to_enum(:find_all) unless block; me.__core__find_all(&block); end
  def __super__each_with_index(&block); me = self; return me.to_enum(:each_with_index) unless block; me.__core__each_with_index(&block); end
  def __super__all?(&block); me = self; block ? me.__core__all?(&block) : me.__core__all?; end
end

class Array
  # what a comparison's block gives, as a number
  def self.__sign(order)
    raise ArgumentError, "comparison of the two values failed" if order.nil?
    order
  end

  def __super__op_aref(index, *rest); me = self; rest.empty? ? me.__core__op_aref(index) : me.__core__op_aref(index, rest[0]); end
  def __super__slice(index, *rest); me = self; rest.empty? ? me.__core__op_aref(index) : me.__core__op_aref(index, rest[0]); end
  def __super__op_aset(index, value, *rest); me = self; rest.empty? ? me.__core__op_aset(index, value) : me.__core__op_aset(index, value, rest[0]); end
  def __super__op_lshift(arg); me = self; me.__core__op_lshift(arg); end
  def __super__op_plus(arg); me = self; me.__core__op_plus(arg); end
  def __super__op_minus(arg); me = self; me.__core__op_minus(arg); end
  def __super__op_times(arg); me = self; me.__core__op_times(arg); end
  def __super__op_and(arg); me = self; me.__core__op_and(arg); end
  def __super__op_or(arg); me = self; me.__core__op_or(arg); end
  def __super__op_cmp(arg); me = self; me.__core__op_cmp(arg); end
  def __super__op_eq(arg); me = self; me.__core__op_eq(arg); end
  def __super__eql?(arg); me = self; me.__core__eql?(arg); end
  def __super__include?(arg); me = self; me.__core__include?(arg); end
  def __super__take(arg); me = self; me.__core__take(arg); end
  def __super__drop(arg); me = self; me.__core__drop(arg); end
  def __super__delete_at(arg); me = self; me.__core__delete_at(arg); end
  def __super__replace(arg); me = self; me.__core__replace(arg); end
  def __super__delete(value, &block); me = self; block && !me.__core__include?(value) ? block.call(value) : me.__core__delete(value); end
  def __super__push(*values); me = self; values.each { |value| me.__core__op_lshift(value) }; me; end
  def __super__append(*values); me = self; values.each { |value| me.__core__op_lshift(value) }; me; end
  def __super__unshift(*values); me = self; values.reverse.each { |value| me.__core__unshift(value) }; me; end
  def __super__prepend(*values); me = self; values.reverse.each { |value| me.__core__unshift(value) }; me; end
  def __super__concat(*lists); me = self; lists.each { |list| me.__core__concat(list) }; me; end
  def __super__insert(index, *values); me = self; me.__core__insert(index, *values); end
  def __super__pop(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    args.empty? ? me.__core__pop : me.__core__pop(args[0])
  end
  def __super__shift(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    args.empty? ? me.__core__shift : me.__core__shift(args[0])
  end
  def __super__first(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    args.empty? ? me.__core__first : me.__core__first(args[0])
  end
  def __super__last(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    args.empty? ? me.__core__last : me.__core__last(args[0])
  end
  def __super__join(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    args.empty? ? me.__core__join : me.__core__join(args[0])
  end
  def __super__flatten!(depth = nil); me = self
    return nil unless me.any?(Array)
    me.replace(me.__super__flatten(depth))
  end
  def __super__shuffle!; me = self; me.replace(me.shuffle); end
  def __super__flatten(*args); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1
    depth = args[0]
    return me.__core__flatten if depth.nil? || depth < 0
    out = []
    me.each { |item| Array === item && depth > 0 ? out.concat(item.__super__flatten(depth - 1)) : out << item }
    out
  end
  def __super__uniq(&block); me = self; block ? me.__core__uniq(&block) : me.__core__uniq; end
  def __super__uniq!(&block); me = self; block ? me.__core__uniq!(&block) : me.__core__uniq!; end
  def __super__sort(&block); me = self; block ? me.__core__sort(&block) : me.__core__sort; end
  def __super__sort!(&block); me = self; block ? me.__core__sort!(&block) : me.__core__sort!; end
  def __super__sum(&block); me = self; block ? me.__core__sum(&block) : me.__core__sum; end
  def __super__any?(&block); me = self; block ? me.__core__any?(&block) : me.__core__any?; end
  def __super__all?(&block); me = self; block ? me.__core__all?(&block) : me.__core__all?; end
  def __super__min(count = nil, &block); me = self
    return count ? me.__core__min(count) : me.__core__min unless block
    return me.sort(&block).first(count) if count
    me.inject { |a, b| Array.__sign(block.call(b, a)) < 0 ? b : a }
  end
  def __super__max(count = nil, &block); me = self
    return count ? me.__core__max(count) : me.__core__max unless block
    return me.sort(&block).reverse.first(count) if count
    me.inject { |a, b| Array.__sign(block.call(b, a)) > 0 ? b : a }
  end
  def __super__to_h(&block); me = self; block ? me.__core__to_h(&block) : me.__core__to_h; end
  def __super__index(*args, &block); me = self; return Enumerator::Producer.new { |run| me.__core__index(&run) }.to_enum(:each) unless block || !args.empty?; block ? me.__core__index(&block) : me.__core__index(args[0]); end
  def __super__find_index(*args, &block); me = self; return Enumerator::Producer.new { |run| me.__core__index(&run) }.to_enum(:each) unless block || !args.empty?; block ? me.__core__index(&block) : me.__core__index(args[0]); end
  def __super__count(*args, &block); me = self; return me.__core__count(&block) if block; args.empty? ? me.__core__size : me.__core__count(args[0]); end
  def __super__dig(index, *rest); me = self; found = me.__core__op_aref(index); rest.empty? || found.nil? ? found : found.dig(*rest); end
  def __super__fetch(index, *rest, &block); me = self
    return index >= -me.size && index < me.size ? me.__core__op_aref(index) : block.call(index) if block
    rest.empty? ? me.__core__fetch(index) : me.__core__fetch(index, rest[0])
  end
  def __super__values_at(*indexes); me = self; indexes.map { |index| me.__core__op_aref(index) }; end
  def __super__each(&block); me = self; return me.to_enum(:each) unless block; me.__core__each(&block); end
  def __super__each_with_index(&block); me = self; return me.to_enum(:each_with_index) unless block; me.__core__each_with_index(&block); end
  def __super__each_index(&block); me = self; return me.to_enum(:each_index) unless block; me.__core__each_index(&block); end
  def __super__reverse_each(&block); me = self; return me.to_enum(:reverse_each) unless block; me.__core__reverse_each(&block); end
  def __super__map(&block); me = self; return me.to_enum(:map) unless block; me.__core__map(&block); end
  def __super__collect(&block); me = self; return me.to_enum(:collect) unless block; me.__core__collect(&block); end
  def __super__map!(&block); me = self; return me.to_enum(:map!) unless block; me.__core__map!(&block); end
  def __super__collect!(&block); me = self; return Enumerator::Producer.new { |run| me.__core__collect!(&run) }.to_enum(:each) unless block; me.__core__collect!(&block); end
  def __super__select(&block); me = self; return me.to_enum(:select) unless block; me.__core__select(&block); end
  def __super__filter(&block); me = self; return me.to_enum(:filter) unless block; me.__core__filter(&block); end
  def __super__select!(&block); me = self; return me.to_enum(:select!) unless block; me.__core__select!(&block); end
  def __super__filter!(&block); me = self; return me.to_enum(:filter!) unless block; me.__core__filter!(&block); end
  def __super__reject(&block); me = self; return me.to_enum(:reject) unless block; me.__core__reject(&block); end
  def __super__reject!(&block); me = self; return me.to_enum(:reject!) unless block; me.__core__reject!(&block); end
  def __super__keep_if(&block); me = self; return me.to_enum(:keep_if) unless block; me.__core__keep_if(&block); end
  def __super__delete_if(&block); me = self; return me.to_enum(:delete_if) unless block; me.__core__delete_if(&block); end
  def __super__flat_map(&block); me = self; return me.to_enum(:flat_map) unless block; me.__core__flat_map(&block); end
  def __super__filter_map(&block); me = self; return me.to_enum(:filter_map) unless block; me.__core__filter_map(&block); end
  def __super__sort_by(&block); me = self; return me.to_enum(:sort_by) unless block; me.__core__sort_by(&block); end
  def __super__sort_by!(&block); me = self; return me.to_enum(:sort_by!) unless block; me.__core__sort_by!(&block); end
  def __super__tally(*into); me = self
    return me.__core__tally if into.empty?
    raise ArgumentError, "wrong number of arguments (given #{into.size}, expected 0..1)" if into.size > 1

    counts = into[0].to_hash
    me.__core__tally.each { |value, count| counts[value] = counts.fetch(value, 0) + count }
    counts
  end
  def __super__rindex(*args, &block); me = self
    return me.to_enum(:rindex) unless block || !args.empty?

    place = me.size
    while (place -= 1) >= 0
      place = me.size - 1 if place >= me.size
      return place if args.empty? ? block.call(me.__core__op_aref(place)) : me.__core__op_aref(place) == args[0]
    end
    nil
  end
  def __super__combination(count, &block); me = self; return me.to_enum(:combination, count) unless block; me.__core__combination(count).each(&block); me; end
  def __super__permutation(*count, &block); me = self
    return me.to_enum(:permutation, *count) unless block

    count.empty? || count[0].nil? ? me.__core__permutation(&block) : me.__core__permutation(count[0], &block)
  end
  def __super__repeated_combination(count, &block); me = self; return me.to_enum(:repeated_combination, count) unless block; me.__core__repeated_combination(count, &block); end
  def __super__repeated_permutation(count, &block); me = self; return me.to_enum(:repeated_permutation, count) unless block; me.__core__repeated_permutation(count, &block); end
  def __super__product(*lists, &block); me = self
    rows = me.map { |value| [value] }
    lists.each { |list| rows = rows.flat_map { |row| list.to_ary.map { |value| row + [value] } } }
    return rows unless block

    rows.each(&block)
    me
  end
  def __super__grep(pattern, &block); me = self; block ? me.__core__grep(pattern, &block) : me.__core__grep(pattern); end
  def __super__grep_v(pattern, &block); me = self; block ? me.__core__grep_v(pattern, &block) : me.__core__grep_v(pattern); end
  def __super__drop_while(&block); me = self; return me.to_enum(:drop_while) unless block; me.__core__drop_while(&block); end
  def __super__chunk(&block); me = self; return me.to_enum(:chunk) unless block; me.__core__chunk(&block); end
  def __super__slice_when(&block); me = self; me.__core__slice_when(&block); end
  def __super__lazy; me = self; me.__core__lazy; end
  def __super__group_by(&block); me = self; return me.to_enum(:group_by) unless block; me.__core__group_by(&block); end
  def __super__partition(&block); me = self; return me.to_enum(:partition) unless block; me.__core__partition(&block); end
  def __super__find(&block); me = self; return me.to_enum(:find) unless block; me.__core__find(&block); end
  def __super__detect(&block); me = self; return me.to_enum(:detect) unless block; me.__core__detect(&block); end
  def __super__find_all(&block); me = self; return me.to_enum(:find_all) unless block; me.__core__find_all(&block); end
  def __super__min_by(count = nil, &block); me = self
    return count ? me.to_enum(:min_by, count) : me.to_enum(:min_by) unless block

    count ? me.__core__min_by(count, &block) : me.__core__min_by(&block)
  end
  def __super__max_by(count = nil, &block); me = self
    return count ? me.to_enum(:max_by, count) : me.to_enum(:max_by) unless block

    count ? me.__core__max_by(count, &block) : me.__core__max_by(&block)
  end
  def __super__to_a; me = self; me.__core__to_a; end
  def __super__to_s; me = self; me.__core__to_s; end
  def __super__inspect; me = self; me.__core__inspect; end
  def __super__hash; me = self; me.__core__hash; end
  def __super__size; me = self; me.__core__size; end
  def __super__length; me = self; me.__core__length; end
  def __super__empty?; me = self; me.__core__empty?; end
  def __super__dup; me = self; me.__core__dup; end
  def __super__clone; me = self; me.__core__clone; end
  def __super__freeze; me = self; me.__core__freeze; end
  def __super__clear; me = self; me.__core__clear; end
  def __super__compact; me = self; me.__core__compact; end
  def __super__compact!; me = self; me.__core__compact!; end
  def __super__reverse; me = self; me.__core__reverse; end
  def __super__reverse!; me = self; me.__core__reverse!; end
end

# The Enumerators of core methods that the runtime has no list of (enum_super_id): each runs the core method with the block
module Enumerable
  def __super__chunk(&block); me = self; return me.to_enum(:chunk) unless block; me.__core__chunk(&block); end
  def __super__take_while(&block); me = self; return me.to_enum(:take_while) unless block; me.__core__take_while(&block); end
  def __super__drop_while(&block); me = self; return me.to_enum(:drop_while) unless block; me.__core__drop_while(&block); end
  def __super__minmax_by(&block); me = self; return me.to_enum(:minmax_by) unless block; me.__core__minmax_by(&block); end
  def __super__each_entry(&block); me = self; return me.to_enum(:each_entry) unless block; me.__core__each_entry(&block); end
  def __super__reverse_each(&block); me = self; return me.to_enum(:reverse_each) unless block; me.__core__reverse_each(&block); end
  def __super__each_with_index(&block); me = self; return me.to_enum(:each_with_index) unless block; me.__core__each_with_index(&block); end
  def __super__find_index(&block); me = self; return me.to_enum(:find_index) unless block; me.__core__find_index(&block); end
  def __super__each_slice(size, &block); me = self; return me.to_enum(:each_slice, size) unless block; me.__core__each_slice(size, &block); end
  def __super__each_cons(size, &block); me = self; return me.to_enum(:each_cons, size) unless block; me.__core__each_cons(size, &block); end
  def __super__find(*missing, &block); me = self
    return me.to_enum(:find, *missing) unless block
    me.each_entry { |value| return value if block.call(value) }
    missing[0]&.call
  end
  def __super__detect(*missing, &block); me = self
    return me.to_enum(:detect, *missing) unless block
    me.each_entry { |value| return value if block.call(value) }
    missing[0]&.call
  end
end

class Object
  def __super__to_s; me = self; me.__core__to_s; end
  def __super__inspect; me = self; me.__core__inspect; end
  def __super__hash; me = self; me.__core__hash; end
  def __super__dup; me = self; me.__core__dup; end
  def __super__clone; me = self; me.__core__clone; end
  def __super__freeze; me = self; me.__core__freeze; end
  def __super__frozen?; me = self; me.__core__frozen?; end
  def __super__class; me = self; me.__core__class; end
  def __super__object_id; me = self; me.__core__object_id; end
  def __super__instance_variables; me = self; me.__core__instance_variables; end
  def __super__to_enum; me = self; me.__core__to_enum; end
  def __super__singleton_class; me = self; me.__core__singleton_class; end
  def __super__next_values; me = self; me.__core__next_values; end
  def __super__peek_values; me = self; me.__core__peek_values; end
  def __super__itself; me = self; me.__core__itself; end
  def __super__nil?; me = self; me.__core__nil?; end
  def __super__op_eq(arg); me = self; me.__core__op_eq(arg); end
  def __super__op_neq(arg); me = self; me.__core__op_neq(arg); end
  def __super__eql?(arg); me = self; me.__core__eql?(arg); end
  def __super__equal?(arg); me = self; me.__core__equal?(arg); end
  def __super__op_eqq(arg); me = self; me.__core__op_eqq(arg); end
  def __super__op_cmp(arg); me = self; me.__core__op_cmp(arg); end
  def __super__is_a?(arg); me = self; me.__core__is_a?(arg); end
  def __super__kind_of?(arg); me = self; me.__core__kind_of?(arg); end
  def __super__instance_of?(arg); me = self; me.__core__instance_of?(arg); end
  def __super__instance_variable_get(arg); me = self; me.__core__instance_variable_get(arg); end
  def __super__instance_variable_defined?(arg); me = self; me.__core__instance_variable_defined?(arg); end
  def __super__method(arg); me = self; me.__core__method(arg); end
  def __super__op_match(arg); me = self; me.__core__op_match(arg); end
  def __super__instance_variable_set(name, value); me = self; me.__core__instance_variable_set(name, value); end
  def __super__methods(all = true); me = self; me.__core__methods(all); end
  def __super__tap(&block); me = self; block.call(me); me; end
  def __super__then(&block); me = self; block.call(me); end
  def __super__display(port = $stdout); port.write(self); nil; end
end

class Module
  def __super__name; me = self; me.__core__name; end
  def __super__to_s; me = self; me.__core__to_s; end
  def __super__inspect; me = self; me.__core__inspect; end
  def __super__ancestors; me = self; me.__core__ancestors; end
  def __super__included_modules; me = self; me.ancestors.reject { |one| one.equal?(me) || one.is_a?(Class) }; end
  def __super__constants; me = self; me.__core__constants; end
  def __super__hash; me = self; me.__core__hash; end
  def __super__freeze; me = self; me.__core__freeze; end
  def __super__op_eqq(arg); me = self; me.__core__op_eqq(arg); end
  def __super__op_eq(arg); me = self; me.__core__op_eq(arg); end
  def __super__op_lt(arg); me = self; me.__core__op_lt(arg); end
  def __super__op_le(arg); me = self; me.__core__op_le(arg); end
  def __super__op_gt(arg); me = self; me.__core__op_gt(arg); end
  def __super__op_ge(arg); me = self; me.__core__op_ge(arg); end
  def __super__op_cmp(arg); me = self; me.__core__op_cmp(arg); end
  def __super__const_get(arg, inherit = true); me = self; me.__core__const_get(arg, inherit); end
  def __super__const_defined?(arg, inherit = true); me = self; me.__core__const_defined?(arg, inherit); end
  def __super__instance_method(arg); me = self; me.__core__instance_method(arg); end
  def __super__method_defined?(arg); me = self; me.__core__method_defined?(arg); end
  def __super__include?(arg); me = self; me.__core__include?(arg); end
  def __super__class_variable_get(arg); me = self; me.__core__class_variable_get(arg); end
  def __super__const_missing(name); me = self; raise NameError, "uninitialized constant #{me.name}::#{name}"; end
end

class Class
  def __super__subclasses; me = self; me.__core__subclasses; end
  def __super__superclass; me = self; me.__core__superclass; end
  def __super__attached_object; me = self; me.__core__attached_object; end
  def __super__allocate; me = self; me.__core__allocate; end
end

# The functions of Kernel that the runtime has no builtin for
module Kernel
  private

  def String(value)
    return value if value.is_a?(String)
    if value.respond_to?(:to_str)
      string = value.to_str
      return string if string.is_a?(String)
    end
    raise TypeError, "can't convert #{value.class} into String" unless value.respond_to?(:to_s)
    string = value.to_s
    raise TypeError, "can't convert #{value.class} to String (#{value.class}#to_s gives #{string.class})" unless string.is_a?(String)
    string
  end
end

# Enumerator.new(size = nil) { |yielder| ... }: the Enumerator (the runtime's, as to_enum's) of an object whose each runs the block
class Enumerator::Yielder
  def initialize(&block)
    @block = block
  end

  def <<(value)
    @block.call(value)
    self
  end

  def yield(*values) = @block.call(*values)
  def call(*values) = @block.call(*values)

  def to_proc
    yielder = self
    lambda { |*values| yielder.yield(*values) }
  end
end

class Enumerator::Generator
  include Enumerable

  def initialize(&block)
    @block = block
  end

  def each(&block) = @block.call(Enumerator::Yielder.new(&block))

  def inspect = to_s
end

# The Enumerator of a core method without a block whose value is the method's own (`hash.transform_values.with_index { ... }`)
class Enumerator::Producer
  def initialize(&run)
    @run = run
  end

  def each(&block) = @run.call(block)
end

def Enumerator.new(size = nil, &block)
  raise ArgumentError, "no block given" unless block
  Enumerator::Generator.new(&block).to_enum(:each) { size.respond_to?(:call) ? size.call : size }
end

# Warning: the categories (warn's category:, mrbbc_warn_kw, reads them here) and the method that Kernel#warn gives its text to when a
# program defines its own (`module Warning; def self.warn`, `Warning.extend(mod)`)
module Warning
  @categories = { deprecated: false, experimental: true, performance: false, strict_unused_block: false }

  def self.categories = @categories.keys

  def self.__category(category)
    raise TypeError, "wrong argument type #{category.class} (expected Symbol)" unless category.is_a?(Symbol)
    raise ArgumentError, "unknown category: #{category}" unless @categories.key?(category)

    category
  end

  def self.__super__op_aref(category) = @categories[__category(category)]

  def self.__super__op_aset(category, flag)
    @categories[__category(category)] = flag ? true : false
    flag
  end

  def self.__super__warn(message, category: nil)
    raise TypeError, "wrong argument type #{message.class} (expected String)" unless message.is_a?(String)
    return nil if category && !@categories[__category(category)]

    $stderr.write(message)
    nil
  end
end

# String.try_convert and its kin: the value itself, what its conversion gives, or nil without one
def String.try_convert(value)
  return value if value.is_a?(String)

  value.respond_to?(:to_str) ? value.to_str : nil
end

def Array.try_convert(value)
  return value if value.is_a?(Array)

  value.respond_to?(:to_ary) ? value.to_ary : nil
end

def Hash.try_convert(value)
  return value if value.is_a?(Hash)

  value.respond_to?(:to_hash) ? value.to_hash : nil
end

def Regexp.try_convert(value)
  return value if value.is_a?(Regexp)

  raise NotImplementedError, "Regexp.try_convert of an object with a to_regexp is not lowered yet" if value.respond_to?(:to_regexp)
end

# Methods of the core classes that the runtime has no builtin for. A name that a builtin has as well is not defined here: every send
# of it would then be a lookup.
class Array
  def bsearch(&block)
    return to_enum(:bsearch) unless block

    index = bsearch_index(&block)
    index && self[index]
  end

  def bsearch_index(&block)
    return to_enum(:bsearch_index) unless block

    Range.__bsearch(0, size) { |index| block.call(self[index]) }
  end

  def fetch_values(*indexes, &block) = indexes.map { |index| block ? fetch(index, &block) : fetch(index) }

  def intersect?(other)
    raise TypeError, "no implicit conversion of #{other.nil? ? "nil" : other.class} into Array" unless other.is_a?(Array)

    !(self & other).empty?
  end

  def intersection(*others) = others.inject(uniq) { |left, other| left & other }

  def rfind(if_none = nil, &block)
    return if_none.nil? ? to_enum(:rfind) : to_enum(:rfind, if_none) unless block

    index = size
    while (index -= 1) >= 0
      index = size - 1 if index >= size
      value = self[index]
      return value if block.call(value)
    end
    if_none&.call
  end

  def chain(*others) = Enumerator::Chain.new(self, *others)
end

class Hash
  def chain(*others) = Enumerator::Chain.new(self, *others)

  def rehash = replace(to_a.to_h)
end

class Range
  # the first index in from...to that the block says true (find-minimum) or 0 (find-any) of
  def self.__bsearch(from, to)
    found = nil
    while from < to
      middle = from + (to - from) / 2
      answer = yield middle
      case answer
      when true
        found = middle
        to = middle
      when false, nil then from = middle + 1
      when Numeric
        return middle if answer == 0

        answer < 0 ? to = middle : from = middle + 1
      else raise TypeError, "wrong argument type #{answer.class} (must be numeric, true, false or nil)"
      end
    end
    found
  end

  def bsearch(&block)
    return to_enum(:bsearch) unless block

    first = self.begin
    last = self.end
    return __bsearch_float(first, last, &block) if first.is_a?(Float) || last.is_a?(Float)
    raise TypeError, "can't do binary search for #{(first || last).class}" unless (first || last).is_a?(Integer)

    if last.nil?
      step = 1
      until [true, 0].include?(answer = block.call(first + step)) || (answer.is_a?(Numeric) && answer < 0)
        first += step
        step *= 2
      end
      last = first + step + 1
    elsif first.nil?
      step = 1
      until [false, nil, 0].include?(answer = block.call(last - step)) || (answer.is_a?(Numeric) && answer > 0)
        last -= step
        step *= 2
      end
      first = last - step
      last += 1 unless exclude_end?
    else
      last += 1 unless exclude_end?
    end
    Range.__bsearch(first, last, &block)
  end

  # (over the Floats in their order as 64-bit integers, as CRuby searches them)
  private def __bsearch_float(first, last, &block)
    order = lambda { |number|
      bits = [number].pack("G").unpack1("q>")
      bits < 0 ? -(bits & 0x7fffffffffffffff) : bits
    }
    number = lambda { |place| place < 0 ? -[-place].pack("q>").unpack1("G") : [place].pack("q>").unpack1("G") }
    from = order.call(first ? first.to_f : -Float::INFINITY)
    to = order.call(last ? last.to_f : Float::INFINITY)
    found = Range.__bsearch(from, exclude_end? ? to : to + 1) { |place| block.call(number.call(place)) }
    found && number.call(found)
  end

  def chain(*others) = Enumerator::Chain.new(self, *others)
end

# several collections one after another
class Enumerator::Chain < Enumerator
  include Enumerable

  def self.new(*parts) = allocate.__fill(parts)

  def __fill(parts)
    @parts = parts
    self
  end

  def each(*args, &block)
    return to_enum(:each, *args) unless block

    @parts.each { |part| part.each(*args, &block) }
    self
  end

  def size
    total = 0
    @parts.each do |part|
      count = part.size
      return count if count.nil? || (count.is_a?(Float) && count.infinite?)

      total += count
    end
    total
  end

  def inspect = "#<Enumerator::Chain: [#{@parts.map(&:inspect).join(", ")}]>"

  def to_s = inspect
end

# The Enumerators of the Enumerable methods of a Set and a Struct (enum_super_id): each runs the method with the block
class Set
  def __super__map(&block); me = self; return me.to_enum(:map) unless block; me.map(&block); end
  def __super__collect(&block); me = self; return me.to_enum(:collect) unless block; me.collect(&block); end
  def __super__select(&block); me = self; return me.to_enum(:select) unless block; me.select(&block); end
  def __super__filter(&block); me = self; return me.to_enum(:filter) unless block; me.filter(&block); end
  def __super__find_all(&block); me = self; return me.to_enum(:find_all) unless block; me.find_all(&block); end
  def __super__reject(&block); me = self; return me.to_enum(:reject) unless block; me.reject(&block); end
  def __super__filter_map(&block); me = self; return me.to_enum(:filter_map) unless block; me.filter_map(&block); end
  def __super__flat_map(&block); me = self; return me.to_enum(:flat_map) unless block; me.flat_map(&block); end
  def __super__collect_concat(&block); me = self; return me.to_enum(:collect_concat) unless block; me.collect_concat(&block); end
  def __super__group_by(&block); me = self; return me.to_enum(:group_by) unless block; me.group_by(&block); end
  def __super__partition(&block); me = self; return me.to_enum(:partition) unless block; me.partition(&block); end
  def __super__sort_by(&block); me = self; return me.to_enum(:sort_by) unless block; me.sort_by(&block); end
  def __super__min_by(*args, &block); me = self; return me.to_enum(:min_by, *args) unless block; me.min_by(*args, &block); end
  def __super__max_by(*args, &block); me = self; return me.to_enum(:max_by, *args) unless block; me.max_by(*args, &block); end
  def __super__find(&block); me = self; return me.to_enum(:find) unless block; me.find(&block); end
  def __super__detect(&block); me = self; return me.to_enum(:detect) unless block; me.detect(&block); end
end

class Struct
  def __super__map(&block); me = self; return me.to_enum(:map) unless block; me.map(&block); end
  def __super__collect(&block); me = self; return me.to_enum(:collect) unless block; me.collect(&block); end
  def __super__select(&block); me = self; return me.to_enum(:select) unless block; me.select(&block); end
  def __super__filter(&block); me = self; return me.to_enum(:filter) unless block; me.filter(&block); end
  def __super__find_all(&block); me = self; return me.to_enum(:find_all) unless block; me.find_all(&block); end
  def __super__reject(&block); me = self; return me.to_enum(:reject) unless block; me.reject(&block); end
  def __super__filter_map(&block); me = self; return me.to_enum(:filter_map) unless block; me.filter_map(&block); end
  def __super__flat_map(&block); me = self; return me.to_enum(:flat_map) unless block; me.flat_map(&block); end
  def __super__collect_concat(&block); me = self; return me.to_enum(:collect_concat) unless block; me.collect_concat(&block); end
  def __super__group_by(&block); me = self; return me.to_enum(:group_by) unless block; me.group_by(&block); end
  def __super__partition(&block); me = self; return me.to_enum(:partition) unless block; me.partition(&block); end
  def __super__sort_by(&block); me = self; return me.to_enum(:sort_by) unless block; me.sort_by(&block); end
  def __super__min_by(*args, &block); me = self; return me.to_enum(:min_by, *args) unless block; me.min_by(*args, &block); end
  def __super__max_by(*args, &block); me = self; return me.to_enum(:max_by, *args) unless block; me.max_by(*args, &block); end
  def __super__find(&block); me = self; return me.to_enum(:find) unless block; me.find(&block); end
  def __super__detect(&block); me = self; return me.to_enum(:detect) unless block; me.detect(&block); end
end

class Set
  def find_all(&block) = block ? to_a.select(&block) : to_enum(:find_all)

  def classify(&block)
    return to_enum(:classify) unless block

    groups = {}
    each { |value| (groups[block.call(value)] ||= self.class.new) << value }
    groups
  end

  # keeps the elements the block says keep of; nil when none went and it is a bang method
  private def __keep(bang, keep, block)
    gone = to_a.reject { |value| block.call(value) ? keep : !keep }
    gone.each { |value| delete(value) }
    bang && gone.empty? ? nil : self
  end

  def select!(&block) = block ? __keep(true, true, block) : to_enum(:select!)

  def filter!(&block) = block ? __keep(true, true, block) : to_enum(:select!)

  def keep_if(&block) = block ? __keep(false, true, block) : to_enum(:keep_if)

  def reject!(&block) = block ? __keep(true, false, block) : to_enum(:reject!)

  def delete_if(&block) = block ? __keep(false, false, block) : to_enum(:delete_if)

  def map!(&block) = block ? replace(to_a.map(&block)) : to_enum(:collect!)

  def collect!(&block) = block ? replace(to_a.map(&block)) : to_enum(:collect!)

  def replace(other)
    values = other.to_a
    clear
    values.each { |value| add(value) }
    self
  end

  def reset = replace(to_a)

  def flatten!
    return nil unless any? { |value| value.is_a?(Set) }

    replace(flatten)
  end

  def tally(*into) = into.empty? ? to_a.tally : to_a.tally(into[0])

  def take_while(&block) = block ? to_a.take_while(&block) : to_enum(:take_while)

  def drop_while(&block) = block ? to_a.drop_while(&block) : to_enum(:drop_while)

  def find_index(*value, &block)
    return to_enum(:find_index) unless block || !value.empty?

    value.empty? ? to_a.find_index(&block) : to_a.index(value[0])
  end

  def min_by(count = nil, &block)
    return count ? to_enum(:min_by, count) : to_enum(:min_by) unless block

    count ? to_a.min_by(count, &block) : to_a.min_by(&block)
  end

  def max_by(count = nil, &block)
    return count ? to_enum(:max_by, count) : to_enum(:max_by) unless block

    count ? to_a.max_by(count, &block) : to_a.max_by(&block)
  end

  def reverse_each(&block)
    return to_enum(:reverse_each) unless block

    to_a.reverse_each(&block)
    self
  end

  def chain(*others) = Enumerator::Chain.new(self, *others)
end

# The stages of Enumerator::Lazy, by name (the runtime's own ops where it has them, lazy_stage): with_index([name, arguments, block,
# own op]) adds one. A block without an own op gives each run its step, whose value is the Array of the values that go on.
class Enumerator::Lazy
  # (`me`, not self: a call on self takes only the program's methods, and a class of it may have a with_index)
  private def __stage(name, args = [], own = nil, &block)
    me = self
    me.with_index([name, args, block, own])
  end

  private def __stage_of(name, own, block)
    raise ArgumentError, "tried to call lazy #{name} without a block" unless block

    me = self

    me.with_index([name, [], block, own])
  end

  def map(&block) = __stage_of(:map, :map, block)

  def collect(&block) = __stage_of(:collect, :map, block)

  def select(&block) = __stage_of(:select, :select, block)

  def filter(&block) = __stage_of(:filter, :select, block)

  def find_all(&block) = __stage_of(:find_all, :select, block)

  def reject(&block) = __stage_of(:reject, :reject, block)

  def filter_map(&block) = __stage_of(:filter_map, :filter_map, block)

  def take_while(&block) = __stage_of(:take_while, :take_while, block)

  def drop_while(&block) = __stage_of(:drop_while, :drop_while, block)

  def flat_map(&block) = __flat(:flat_map, block)

  def collect_concat(&block) = __flat(:collect_concat, block)

  private def __flat(name, block)
    raise ArgumentError, "tried to call lazy #{name} without a block" unless block

    __stage(name) do
      lambda do |value|
        made = block.call(value)
        made = made.force if made.is_a?(Enumerator::Lazy)
        made.is_a?(Array) ? made : [made]
      end
    end
  end

  def drop(count)
    raise ArgumentError, "attempt to drop negative size" if count.to_i < 0

    __stage(:drop, [count]) do
      left = count.to_i
      ->(value) { left > 0 ? (left -= 1; []) : [value] }
    end
  end

  def uniq(&block)
    __stage(:uniq) do
      seen = {}
      lambda do |value|
        key = block ? block.call(value) : value
        next [] if seen.key?(key)

        seen[key] = true
        [value]
      end
    end
  end

  def take(count)
    raise ArgumentError, "attempt to take negative size" if count.to_i < 0

    me = self

    me.with_index([:take, [count], count.to_i, :take])
  end

  def compact = __stage(:compact) { ->(value) { value.nil? ? [] : [value] } }

  def grep(pattern, &block)
    __stage(:grep, [pattern]) { ->(value) { pattern === value ? [block ? block.call(value) : value] : [] } }
  end

  def grep_v(pattern, &block)
    __stage(:grep_v, [pattern]) { ->(value) { pattern === value ? [] : [block ? block.call(value) : value] } }
  end

  def zip(*others, &block)
    return super if block

    __stage(:zip, others) do
      place = -1
      lists = others.map { |other| other.is_a?(Array) ? other : other.to_enum(:each) }
      lambda do |value|
        place += 1
        row = lists.map do |list|
          next list[place] if list.is_a?(Array)

          begin
            list.next
          rescue StopIteration
            nil
          end
        end
        [[value, *row]]
      end
    end
  end

  def each_cons(size, &block)
    return super if block

    __stage(:each_cons, [size]) do
      last = []
      lambda do |value|
        last = last.size < size ? [*last, value] : [*last.drop(1), value]
        last.size == size ? [last] : []
      end
    end
  end

  def each_slice(size, &block)
    return super if block

    me = self

    me.with_index([:each_slice, [size], size, :each_slice])
  end

  def each_with_index(&block)
    me = self
    return me.with_index([:each_with_index, [0], 0, :with_index]) unless block

    place = -1
    each { |value| block.call(value, place += 1) }
  end

  def self.new(source, size = nil, &block)
    raise ArgumentError, "tried to call lazy new without a block" unless block

    made = Enumerator.new(size) { |out| source.each { |*values| block.call(out, *values) } }
    made.lazy
  end

  def eager = to_enum(:each)

  # the groups of slice_when and the others, made as the values come
  def slice_when(&block)
    source = self
    made = Enumerator.new do |out|
      group = nil
      source.each do |value|
        if group && block.call(group[-1], value)
          out << group
          group = nil
        end
        (group ||= []) << value
      end
      out << group if group
    end
    made.lazy
  end

  def chunk_while(&block) = slice_when { |before, value| !block.call(before, value) }

  def slice_before(*pattern, &block)
    test = pattern.empty? ? block : ->(value) { pattern[0] === value }
    slice_when { |_, value| test.call(value) }
  end

  def slice_after(*pattern, &block)
    test = pattern.empty? ? block : ->(value) { pattern[0] === value }
    slice_when { |before, _| test.call(before) }
  end

  def chunk(&block)
    source = self
    made = Enumerator.new do |out|
      group = nil
      source.each do |value|
        key = block.call(value)
        if group && (group[0] != key || key == :_alone)
          out << group
          group = nil
        end
        next if key.nil? || key == :_separator

        group ? group[1] << value : group = [key, [value]]
      end
      out << group if group
    end
    made.lazy
  end
end

class MatchData
  def string = (pre_match + self[0] + post_match).freeze

  private def __group(group)
    return group if group.is_a?(Integer) && group.abs < size
    raise IndexError, "index #{group} out of matches" if group.is_a?(Integer)
    raise IndexError, "undefined group name reference: #{group}" unless names.include?(group.to_s)

    group
  end

  def byteoffset(group)
    from, to = offset(__group(group))
    return [nil, nil] unless from

    text = string
    [text[0, from].bytesize, text[0, to].bytesize]
  end

  def bytebegin(group) = byteoffset(group)[0]

  def byteend(group) = byteoffset(group)[1]

  def match(group) = self[__group(group)]

  def match_length(group) = match(group)&.length

  def deconstruct_keys(keys)
    raise TypeError, "wrong argument type #{keys.class} (expected Array or nil)" unless keys.nil? || keys.is_a?(Array)
    return named_captures(symbolize_names: true) if keys.nil?
    return {} if keys.size > names.size

    found = {}
    keys.each do |key|
      raise TypeError, "wrong argument type #{key.class} (expected Symbol)" unless key.is_a?(Symbol)
      break unless names.include?(key.name)

      found[key] = self[key]
    end
    found
  end
end

class Regexp
  def named_captures
    found = {}
    source.scan(/\\.|\(\?<([A-Za-z_]\w*)>/m).flatten.compact.each_with_index { |name, index| (found[name] ||= []) << index + 1 }
    found
  end

  def casefold? = options & 1 != 0

  def fixed_encoding? = !source.ascii_only?

  def encoding = source.ascii_only? ? Encoding::US_ASCII : Encoding::UTF_8

  def timeout = nil

  # (a back reference keeps a match from running in linear time)
  def self.linear_time?(pattern, *) = !(pattern.is_a?(Regexp) ? pattern.source : pattern).match?(/\\[1-9k]/)
end

class Encoding
  def names
    case self
    when UTF_8 then %w[UTF-8 CP65001 locale external filesystem]
    when BINARY then %w[ASCII-8BIT BINARY]
    when US_ASCII then %w[US-ASCII ASCII ANSI_X3.4-1968 646]
    else [name]
    end
  end

  # the encoding that a String of both would have, or nil
  def self.compatible?(left, right)
    encodings = [left, right].map do |value|
      case value
      when Encoding then value
      when String, Symbol, Regexp then value.encoding
      end
    end
    return nil if encodings.include?(nil)
    return encodings[0] if encodings[0] == encodings[1]

    texts = [left, right].map { |value| value.is_a?(String) || value.is_a?(Symbol) ? value.to_s : nil }
    return encodings[0] if texts[1]&.empty?
    return texts[1] && texts[0].ascii_only? ? encodings[0] : encodings[1] if texts[0]&.empty?
    # (an ASCII-only String goes with any encoding; an Encoding or a Regexp only as US-ASCII)
    plain = [left, right].map.with_index { |_, index| texts[index] ? texts[index].ascii_only? : encodings[index] == US_ASCII }
    return encodings[0] if plain[1]

    plain[0] ? encodings[1] : nil
  end
end

module Math
  def self.ldexp(fraction, exponent) = fraction.to_f * 2.0**exponent.to_i
end

class Integer
  def ceildiv(other) = -div(0 - other)

  def allbits?(mask) = self & mask == mask

  def anybits?(mask) = self & mask != 0

  def nobits?(mask) = self & mask == 0

  def self.try_convert(value)
    return value if value.is_a?(Integer)
    return nil unless value.respond_to?(:to_int)

    number = value.to_int
    return number if number.nil? || number.is_a?(Integer)

    raise TypeError, "can't convert #{value.class} to Integer (#{value.class}#to_int gives #{number.class})"
  end
end

class Rational
  def magnitude = abs

  def quo(other) = self / other

  def fdiv(other) = to_f / other
end

class Float
  def quo(other) = self / other
end

class NilClass
  def rationalize(_eps = nil) = Rational(0, 1)

  def to_c = Complex(0, 0)
end

class Complex
  def quo(other) = self / other

  def fdiv(other) = Complex(real.fdiv(other), imaginary.fdiv(other))

  def magnitude = abs

  def to_c = self

  def finite? = real.finite? && imaginary.finite?

  def infinite? = real.infinite? || imaginary.infinite? ? 1 : nil

  def denominator = real.denominator.lcm(imaginary.denominator)

  def numerator
    common = denominator
    Complex(real.numerator * (common / real.denominator), imaginary.numerator * (common / imaginary.denominator))
  end

  def coerce(other)
    return [other, self] if other.is_a?(Complex)
    return [Complex(other, 0), self] if other.is_a?(Numeric)

    raise TypeError, "#{other.class} can't be coerced into Complex"
  end
end

class String
  def append_as_bytes(*parts)
    kept = encoding
    force_encoding(Encoding::BINARY)
    parts.each do |part|
      case part
      when Integer then self << (part & 0xff)
      when String then self << part.b
      else
        force_encoding(kept)
        raise TypeError, "wrong argument type #{part.class} (expected String or Integer)"
      end
    end
    force_encoding(kept)
  end

  def dedup = -self

  def each_codepoint(&block)
    return to_enum(:each_codepoint) unless block

    codepoints.each(&block)
    self
  end

  def sum(bits = 16)
    total = 0
    each_byte { |byte| total += byte }
    bits > 0 ? total & ((1 << bits) - 1) : total
  end

  def to_c
    number = '(?:\d[\d_]*(?:\.\d+)?(?:[eE][-+]?\d+)?(?:/\d+)?)'
    value = lambda { |text|
      next 0 if text.nil? || text.empty?
      next Integer("#{text}1") if ["+", "-"].include?(text)
      next text.to_r if text.include?("/")

      text.match?(/[.eE]/) ? text.to_f : text.to_i
    }
    case self
    when /\A\s*([-+]?#{number})@([-+]?#{number})/ then Complex.polar(value.call($1), value.call($2))
    when /\A\s*([-+]?#{number})?([-+]#{number}?)[ij]/ then Complex(value.call($1), value.call($2))
    when /\A\s*(#{number})?[ij]/ then Complex(0, $1 ? value.call($1) : 1)
    when /\A\s*([-+]?#{number})/ then Complex(value.call($1), 0)
    else Complex(0, 0)
    end
  end
end

class Struct
  def deconstruct_keys(keys)
    raise TypeError, "wrong argument type #{keys.class} (expected Array or nil)" unless keys.nil? || keys.is_a?(Array)
    return to_h if keys.nil?
    return {} if keys.size > size

    found = {}
    keys.each do |key|
      break unless key.is_a?(Integer) ? key < size && key >= -size : members.include?(key.is_a?(String) ? key.to_sym : key)

      found[key] = self[key]
    end
    found
  end
end

class Data
  def deconstruct_keys(keys)
    raise TypeError, "wrong argument type #{keys.class} (expected Array or nil)" unless keys.nil? || keys.is_a?(Array)

    keys ? to_h.slice(*keys) : to_h
  end
end

class Time
  def deconstruct_keys(keys)
    raise TypeError, "wrong argument type #{keys.class} (expected Array or nil)" unless keys.nil? || keys.is_a?(Array)

    all = { year: year, month: month, day: day, yday: yday, wday: wday, hour: hour, min: min, sec: sec, subsec: subsec, dst: dst?,
            zone: zone }
    keys ? all.slice(*keys) : all
  end
end

class Enumerator::Chain
  def rewind
    @parts.reverse_each { |part| part.rewind if part.respond_to?(:rewind) }
    self
  end

  def +(other) = Enumerator::Chain.new(self, other)
end

# (1..10).step(3), (1..10) % 3 and 1.step(10, 3): the numbers, counted when they are asked for
class Enumerator::ArithmeticSequence < Enumerator
  include Enumerable

  attr_reader :begin, :end, :step

  def self.new(*args) = allocate.__fill(*args)

  def __fill(first, last, step, exclusive, text)
    @begin = first
    @end = last
    @step = step
    @exclusive = exclusive
    @text = text
    self
  end

  def exclude_end? = @exclusive

  # (the runtime's Enumerator of each answers what steps through the values)
  private def __walk = @__walk ||= to_enum(:each)

  def next = __walk.next
  def next_values = [__walk.next]
  def peek_values = [__walk.peek]
  def peek = __walk.peek

  def rewind
    @__walk = nil
    self
  end

  def __super__with_index(offset = 0, &block); me = self
    walk = me.to_enum(:each)
    block ? walk.with_index(offset, &block) : walk.with_index(offset)
  end

  def __super__with_object(memo, &block); me = self; block ? me.each_with_object(memo, &block) : me.to_enum(:with_object, memo); end

  def +(other) = Enumerator::Chain.new(self, other)

  private def __float? = @begin.is_a?(Float) || @end.is_a?(Float) || @step.is_a?(Float)

  # how many Floats there are from the first to the last (CRuby's ruby_float_step_size)
  private def __float_size
    from = @begin.to_f
    to = @end.to_f
    by = @step.to_f
    count = (to - from) / by
    slack = (from.abs + to.abs + (to - from).abs) / by.abs * Float::EPSILON
    return by > 0 ? (from <= to ? 1 : 0) : (from >= to ? 1 : 0) if by.infinite?
    return count > 0 ? Float::INFINITY : 0 if count.infinite?
    return 0 if count.nan?

    slack = 0.5 if slack > 0.5
    unless @exclusive
      return count < 0 ? 0 : (count + slack).floor + 1
    end
    return 0 if count <= 0

    count = count < 1 ? 0 : (count - slack).floor
    past = (count + 1) * by + from
    count += 1 if from < to ? past < to : past > to
    count + 1
  end

  def size
    return Float::INFINITY if @end.nil?
    return __float_size if __float?

    distance = @step > 0 ? @end - @begin : @begin - @end
    return 0 if distance < 0

    by = @step.abs
    count = (distance / by).floor
    @exclusive && count * by == distance ? count : count + 1
  end

  def each(&block)
    return self unless block

    if @end.nil?
      value = __float? ? @begin.to_f : @begin
      loop do
        block.call(value)
        value += @step
      end
    elsif __float?
      from = @begin.to_f
      to = @end.to_f
      by = @step.to_f
      __float_size.times do |index|
        value = by.infinite? ? from : index * by + from
        value = to if !@exclusive && (by >= 0 ? to < value : value < to)
        block.call(value)
      end
    else
      value = @begin
      size.times do
        block.call(value)
        value += @step
      end
    end
    self
  end

  def first(count = (single = true; 1))
    raise ArgumentError, "attempt to take negative size" if count < 0

    values = []
    each { |value| values.size < count ? values << value : break } if count > 0
    single ? values[0] : values
  end

  def last(count = (single = true; 1))
    raise RangeError, "cannot get the last element of endless arithmetic sequence" if @end.nil?
    raise ArgumentError, "negative array size" if count < 0
    return to_a.last(count) if __float? && !single
    return to_a.last if __float?

    total = size
    return total == 0 ? nil : @begin + (total - 1) * @step if single

    count = total if count > total
    Array.new(count) { |index| @begin + (total - count + index) * @step }
  end

  def reverse_each(&block)
    return to_enum(:reverse_each) unless block

    to_a.reverse_each(&block)
    self
  end

  def ==(other)
    other.is_a?(Enumerator::ArithmeticSequence) && @begin == other.begin && @end == other.end && @step == other.step &&
      @exclusive == other.exclude_end?
  end

  def ===(other) = self == other
  def eql?(other) = self == other
  def hash = [@begin, @end, @step, @exclusive].hash
  def inspect = @text
  def to_s = @text

  # (an Array reads its elements by it: `list[(..-2) % 2]`)
  def __of_array(list)
    from = @begin
    to = @end
    from, to = to, from if @step < 0
    range = Range.new(from, to, @exclusive)
    picked = list[range]
    out = ((from || 0) < -list.size || (from || 0) > list.size) || (to && to < -list.size - 1)
    raise RangeError, "#{@text} out of range" if picked.nil? || (out && @step.abs != 1)

    picked = picked.reverse if @step < 0
    values = []
    index = 0
    while index < picked.size
      values << picked[index]
      index += @step.abs
    end
    values
  end
end

class Range
  def __arith(name, args)
    me = self
    from = me.begin
    to = me.end
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..1)" if args.size > 1

    numbers = from.is_a?(Numeric) && (to.nil? || to.is_a?(Numeric)) || (from.nil? && to.is_a?(Numeric))
    by = args.empty? ? 1 : args[0]
    raise ArgumentError, "step is required for non-numeric ranges" if args.empty? && !numbers && !from.is_a?(String)
    raise ArgumentError, "step can't be 0" if by == 0
    unless numbers
      raise ArgumentError, "#step iteration for beginless ranges is meaningless" if from.nil?

      return me.to_enum(name, *args)
    end
    return me.to_enum(name, *args) unless by.is_a?(Numeric)

    text = name == :% ? "((#{me.inspect}).%(#{args[0].inspect}))" : "((#{me.inspect}).step#{"(#{args[0].inspect})" unless args.empty?})"
    Enumerator::ArithmeticSequence.new(from, to, by, me.exclude_end?, text)
  end

  def __super__op_mod(step); me = self; me.__arith(:%, [step]); end

  # the values of a step that is no number's: each is the one before plus the step (a String's are every n-th of its each)
  def __super__step(*args, &block); me = self
    return me.__arith(:step, args) unless block

    from = me.begin
    to = me.end
    if from.is_a?(Numeric)
      raise ArgumentError, "step can't be 0" if args[0] == 0
      sequence = me.__arith(:step, args)
      sequence.each(&block)
      return me
    end
    raise ArgumentError, "#step iteration for beginless ranges is meaningless" if from.nil?
    raise ArgumentError, "step is required for non-numeric ranges" if args.empty? && !from.is_a?(String)

    by = args.empty? ? 1 : args[0]
    if by.is_a?(Integer) && (from.is_a?(String) || from.is_a?(Symbol))
      raise ArgumentError, "step can't be 0" if by == 0
      raise ArgumentError, "step can't be negative" if by < 0

      me.each_with_index { |value, index| block.call(value) if index % by == 0 }
      return me
    end
    value = from
    until to && (me.exclude_end? ? (value <=> to) >= 0 : (value <=> to) > 0)
      block.call(value)
      value += by
    end
    me
  end

  def all?(*pattern, &block)
    each_entry { |value| return false unless pattern.empty? ? (block ? block.call(value) : value) : pattern[0] === value }
    true
  end

  def minmax(&block) = block ? to_a.minmax(&block) : [min, max]
end

class Numeric
  def self.__steps(from, args, by, to)
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..2)" if args.size > 2
    raise ArgumentError, "to is given twice" if !args.empty? && !to.nil?
    raise ArgumentError, "step is given twice" if args.size > 1 && !by.nil?

    step = args.size > 1 ? args[1] : by
    raise ArgumentError, "step must be numeric" if args.size > 1 && args[1].nil?
    raise ArgumentError, "step can't be 0" if step == 0

    parts = args.map(&:inspect)
    parts << "by: #{by.inspect}" unless by.nil?
    parts << "to: #{to.inspect}" unless to.nil?
    text = "(#{from.inspect}.step#{"(#{parts.join(", ")})" unless parts.empty?})"
    Enumerator::ArithmeticSequence.new(from, args.empty? ? to : args[0], step.nil? ? 1 : step, false, text)
  end

  def __super__step(*args, by: nil, to: nil, &block); me = self
    steps = Numeric.__steps(me, args, by, to)
    return steps unless block

    steps.each(&block)
    me
  end

  # (the runtime's way in with keywords: the last argument is their Hash)
  def __super__step_kw(*args); me = self
    options = args.pop
    options.each_key { |name| raise ArgumentError, "unknown keyword: #{name.inspect}" unless name == :by || name == :to }
    Numeric.__steps(me, args, options[:by], options[:to])
  end
end

# Enumerator.product(a, b): the rows of the lists, made when they are asked for
class Enumerator::Product < Enumerator
  include Enumerable

  def self.new(*lists) = allocate.__fill(lists)

  def __fill(lists)
    @lists = lists
    self
  end

  def each(&block)
    return self unless block

    __rows(0, [], &block)
    self
  end

  private def __rows(index, row, &block)
    return block.call(row) if index == @lists.size

    @lists[index].each_entry { |value| __rows(index + 1, row + [value], &block) }
  end

  def size
    total = 1
    @lists.each do |list|
      count = list.size
      return count if count.nil?

      total *= count
    end
    total
  end

  def rewind
    @lists.reverse_each { |list| list.rewind if list.respond_to?(:rewind) }
    self
  end

  def inspect = "#<Enumerator::Product: [#{@lists.map(&:inspect).join(", ")}]>"
  def to_s = inspect
end

def Enumerator.product(*lists, &block)
  rows = Enumerator::Product.new(*lists)
  return rows unless block

  rows.each(&block)
end

class String
  # The Strings with a block: each character, code point, ... is yielded, and the value is the String
  def __super__chars(&block); me = self; return me.__core__chars unless block; me.__core__chars.each(&block); me; end
  def __super__bytes(&block); me = self; return me.__core__bytes unless block; me.__core__bytes.each(&block); me; end
  def __super__codepoints(&block); me = self; return me.__core__codepoints unless block; me.__core__codepoints.each(&block); me; end
  def __super__grapheme_clusters(&block); me = self
    return me.__core__grapheme_clusters unless block

    me.__core__grapheme_clusters.each(&block)
    me
  end

  def __super__split(*args, &block); me = self
    raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..2)" if args.size > 2

    parts = args.empty? ? me.split : args.size == 1 ? me.split(args[0]) : me.split(args[0], args[1])
    return parts unless block

    parts.each(&block)
    me
  end

  def each_grapheme_cluster(&block)
    return to_enum(:each_grapheme_cluster) { grapheme_clusters.size } unless block

    grapheme_clusters.each(&block)
    self
  end

  # strip and its kin of character sets (CRuby 4.0): what goes from the ends is any character that is in every set
  def __super____strip_sets(sets, left, right)
    me = self
    text = me.chars
    inside = lambda { |char| sets.all? { |set| char.__core__delete(set).empty? } }
    from = 0
    to = text.size
    from += 1 while left && from < to && inside.call(text[from])
    to -= 1 while right && to > from && inside.call(text[to - 1])
    me[from, to - from]
  end

  def __super__strip(*sets); me = self; sets.empty? ? me.__core__strip : me.__super____strip_sets(sets, true, true); end
  def __super__lstrip(*sets); me = self; sets.empty? ? me.__core__lstrip : me.__super____strip_sets(sets, true, false); end
  def __super__rstrip(*sets); me = self; sets.empty? ? me.__core__rstrip : me.__super____strip_sets(sets, false, true); end

  def __super__strip!(*sets); me = self
    return me.__core__strip! if sets.empty?

    kept = me.__super____strip_sets(sets, true, true)
    kept == me ? nil : me.replace(kept)
  end

  def __super__lstrip!(*sets); me = self
    return me.__core__lstrip! if sets.empty?

    kept = me.__super____strip_sets(sets, true, false)
    kept == me ? nil : me.replace(kept)
  end

  def __super__rstrip!(*sets); me = self
    return me.__core__rstrip! if sets.empty?

    kept = me.__super____strip_sets(sets, false, true)
    kept == me ? nil : me.replace(kept)
  end

  # a String as the pattern is a Regexp of its text
  def __super__match(pattern, position = 0, &block); me = self
    pattern = Regexp.new(pattern) if pattern.is_a?(String)
    raise TypeError, "wrong argument type #{pattern.class} (expected Regexp)" unless pattern.is_a?(Regexp)

    found = pattern.match(me, position)
    found && block ? block.call(found) : found
  end

  def __super__match?(pattern, position = 0); me = self
    pattern = Regexp.new(pattern) if pattern.is_a?(String)
    raise TypeError, "wrong argument type #{pattern.class} (expected Regexp)" unless pattern.is_a?(Regexp)

    pattern.match?(me, position)
  end

  def __super__gsub(pattern, *rest, &block); me = self
    return me.to_enum(:gsub, pattern) if rest.empty? && !block
    return me.gsub(pattern, &block) if rest.empty?

    me.gsub(pattern, rest[0])
  end

  def __super__gsub!(pattern, *rest, &block); me = self
    return me.to_enum(:gsub!, pattern) if rest.empty? && !block
    return me.gsub!(pattern, &block) if rest.empty?

    me.gsub!(pattern, rest[0])
  end

  def upto(last, *exclusive, &block)
    return to_enum(:upto, last, *exclusive) unless block

    __upto(last, exclusive[0], &block)
  end

  private def __upto(last, exclusive, &block)
    text = self
    until text.size > last.size
      at_end = text == last
      block.call(text) unless at_end && exclusive
      break if at_end

      text = text.succ
    end
    self
  end
end

class Integer
  def __super__inspect(base = 10); me = self; me.to_s(base); end

  # (of a Bignum; the runtime's own answer a smaller one)
  def __super__op_aref(index, *count); me = self
    if index.is_a?(Range)
      from = index.begin || 0
      return (me >> from) if index.end.nil?

      width = index.end - from + (index.exclude_end? ? 0 : 1)
      return width < 0 ? me >> from : (me >> from) & ((1 << width) - 1)
    end
    return (me >> index) & ((1 << count[0]) - 1) unless count.empty?

    index < 0 ? 0 : (me >> index) & 1
  end

  def __super__bit_length; me = self
    me = ~me if me < 0
    length = 0
    while me > 0xffffffff
      me >>= 32
      length += 32
    end
    while me > 0
      me >>= 1
      length += 1
    end
    length
  end

  def __super__size; me = self; me.abs > 0x3fffffffffffffff ? [(me.abs.bit_length + 7) / 8, 8].max : 8; end

  def __super__upto(last, &block); me = self
    return me.to_enum(:upto, last) unless block

    value = me
    while value <= last
      block.call(value)
      value += 1
    end
    me
  end

  def __super__downto(last, &block); me = self
    return me.to_enum(:downto, last) unless block

    value = me
    while value >= last
      block.call(value)
      value -= 1
    end
    me
  end

  def __super__div(other); me = self
    raise ZeroDivisionError, "divided by 0" if other == 0

    (me / other).floor
  end
end

class Rational
  # the simplest number from low to high
  def self.__simplest(low, high)
    p0 = 0
    p1 = 1
    q0 = 1
    q1 = 0
    loop do
      whole = low.ceil
      if whole <= high
        return Rational(whole * p1 + p0, whole * q1 + q0)
      end
      k = whole - 1
      p0, p1 = p1, k * p1 + p0
      q0, q1 = q1, k * q1 + q0
      low, high = Rational(1, 1) / (high - k), Rational(1, 1) / (low - k)
    end
  end

  def rationalize(*eps)
    return self if eps.empty?

    slack = eps[0].abs
    slack = slack.to_r if slack.is_a?(Float)
    from = abs - slack
    to = abs + slack
    return self if from == to

    found = from <= 0 ? Rational(0, 1) : Rational.__simplest(from, to)
    self < 0 ? -found : found
  end

  def __digits(digits, exact)
    raise TypeError, "not an integer" unless digits.is_a?(Integer)

    me = self
    scale = Rational(10**digits.abs, 1)
    scale = Rational(1, 10**-digits) if digits < 0
    whole = exact.call(me * scale)
    digits > 0 ? Rational(whole, 1) / scale : (Rational(whole, 1) / scale).to_i
  end

  def __super__floor(digits = 0); me = self; me.__digits(digits, lambda { |r| r.numerator.div(r.denominator) }); end
  def __super__ceil(digits = 0); me = self; me.__digits(digits, lambda { |r| -(-r.numerator).div(r.denominator) }); end
  def __super__truncate(digits = 0); me = self; me < 0 ? me.ceil(digits) : me.floor(digits); end

  def __super__round(digits = 0, half: :up); me = self
    raise ArgumentError, "invalid rounding mode: #{half}" unless [nil, :up, :down, :even, "up", "down", "even"].include?(half)

    me.__digits(digits, lambda { |r|
      size = r.abs
      whole = size.numerator.div(size.denominator)
      twice = (size - whole) * 2
      up = twice > 1 || (twice == 1 && (half.nil? || half.to_sym == :up || (half.to_sym == :even && whole.odd?)))
      whole += 1 if up
      r < 0 ? -whole : whole
    })
  end

  def __super__div(other); me = self
    raise ZeroDivisionError, "divided by 0" if other == 0
    (me / other).floor
  end

  def __super__round_half(digits, half); me = self; me.__super__round(digits, half: half); end

  def __super__op_pow(other); me = self
    other = other.numerator if other.is_a?(Rational) && other.denominator == 1
    return me.to_f**other unless other.is_a?(Integer)
    return Rational(me.numerator**other, me.denominator**other) if other >= 0
    raise ZeroDivisionError, "divided by 0" if me == 0

    Rational(me.denominator**-other, me.numerator**-other)
  end
end

class Float
  def rationalize(*eps)
    raise FloatDomainError, nan? ? "NaN" : self > 0 ? "Infinity" : "-Infinity" if nan? || infinite?
    return to_r.rationalize(eps[0]) unless eps.empty?
    return Rational(to_i, 1) if self == to_i

    fraction, exponent = Math.frexp(abs)
    twice = Math.ldexp(fraction, 53).to_i * 2
    scale = 1 << (54 - exponent)
    found = Rational.__simplest(Rational(twice - 1, scale), Rational(twice + 1, scale))
    self < 0 ? -found : found
  end
end

class Complex
  def __super__op_pow(other); me = self
    return Complex(1, 0) if other == 0
    if other.is_a?(Integer) && other > 0
      found = nil
      base = me
      while other > 0
        found = found ? found * base : base if other.odd?
        other >>= 1
        base *= base if other > 0
      end
      return found
    end
    if other.is_a?(Complex)
      radius, angle = me.polar
      return Complex.polar(Math.exp(other.real * Math.log(radius) - other.imaginary * angle), angle * other.real + other.imaginary * Math.log(radius))
    end
    radius, angle = me.polar
    Complex.polar(radius.to_f**other, angle * other)
  end
end

class MatchData
  def __super__op_aref(index, *count); me = self
    return me.__core__op_aref(index) if count.empty? && !index.is_a?(Range)

    count.empty? ? me.to_a[index] : me.to_a[index, count[0]]
  end
end

class Set
  # the block of two arguments says which elements go together
  def __divide_pairs(block)
    values = to_a
    root = values.each_index.to_a
    find = lambda { |index|
      index = root[index] until root[index] == index
      index
    }
    values.each_index do |i|
      (0...i).each do |j|
        next unless block.call(values[i], values[j]) && block.call(values[j], values[i])

        a = find.call(i)
        b = find.call(j)
        root[a < b ? b : a] = a < b ? a : b
      end
    end
    groups = {}
    values.each_with_index { |value, index| (groups[find.call(index)] ||= self.class.new) << value }
    Set.new(groups.values)
  end

  def divide(&block)
    return to_enum(:divide) unless block

    block.arity == 2 ? __divide_pairs(block) : Set.new(classify(&block).values)
  end
end

class Module
  def __super__attr = []
  def __super__attr_reader = []
  def __super__attr_writer = []
  def __super__attr_accessor = []
  def __super__private_class_method; me = self; me; end
  def __super__private_constant; me = self; me; end
  def __super__public_constant; me = self; me; end
  def __super__deprecate_constant; me = self; me; end

  def public_class_method(*names)
    names.flatten.each { |name| singleton_class.send(:public, name) }
    self
  end

  # (refinements are given to the class itself, and a method that undef takes away is not listed)
  def refinements = []
  def undefined_instance_methods = []
end

def Module.used_modules = []
def Module.used_refinements = []

class Exception
  def self.to_tty? = $stderr.tty?

  def __super__detailed_message(highlight: false, **_options); me = self
    text = me.message.to_s
    name = me.class.to_s
    text = name == "RuntimeError" ? "unhandled exception" : name if (bare = text.empty?)
    return highlight ? "\e[1;4m#{text}\e[m" : text if bare

    first, rest = text.split("\n", 2)
    return "#{first} (#{name})#{"\n#{rest}" if rest}" unless highlight

    "\e[1m#{first} (\e[1;4m#{name}\e[m\e[1m)\e[m#{"\n#{rest.lines.map { |line| "\e[1m#{line.chomp}\e[m" }.join("\n")}" if rest}"
  end
end

class Encoding
  def __super__ascii_compatible?; me = self; !%w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE UTF-16 UTF-32].include?(me.to_s); end

  def self.locale_charmap = "UTF-8"
end

# (questions of a file's mode: the runtime's stat has them)
class File
  def self.__stat_of(path)
    stat(path)
  rescue SystemCallError
    nil
  end

  def self.blockdev?(path) = __stat_of(path)&.blockdev? || false
  def self.chardev?(path) = __stat_of(path)&.chardev? || false
  def self.pipe?(path) = __stat_of(path)&.pipe? || false
  def self.socket?(path) = __stat_of(path)&.socket? || false
  def self.setuid?(path) = __stat_of(path)&.setuid? || false
  def self.setgid?(path) = __stat_of(path)&.setgid? || false
  def self.sticky?(path) = __stat_of(path)&.sticky? || false
  def self.world_readable?(path) = __stat_of(path)&.world_readable?
  def self.world_writable?(path) = __stat_of(path)&.world_writable?

  # a shell pattern: * and ? stop at a / with FNM_PATHNAME, **/ goes through directories, a leading dot needs a dot or FNM_DOTMATCH
  def self.fnmatch(pattern, path, flags = 0)
    pattern = pattern.to_path if pattern.respond_to?(:to_path)
    path = path.to_path if path.respond_to?(:to_path)
    return __braces(pattern).any? { |one| __fnmatch(one, path, flags) } if flags & 16 != 0

    __fnmatch(pattern, path, flags)
  end

  def self.fnmatch?(pattern, path, flags = 0) = fnmatch(pattern, path, flags)

  def self.__braces(pattern)
    depth = 0
    from = nil
    cuts = []
    index = 0
    while index < pattern.size
      char = pattern[index]
      if char == "\\" then index += 1
      elsif char == "{"
        from ||= index
        depth += 1
      elsif char == "," && depth == 1 then cuts << index
      elsif char == "}" && depth > 0
        depth -= 1
        if depth == 0
          head = pattern[0, from]
          tail = pattern[index + 1, pattern.size]
          starts = [from, *cuts]
          ends = [*cuts, index]
          return starts.zip(ends).flat_map { |a, b| __braces(head + pattern[a + 1, b - a - 1] + tail) }
        end
      end
      index += 1
    end
    [pattern]
  end

  def self.__fnmatch(pattern, path, flags)
    slash = flags & 2 != 0
    return __fnmatch_part(pattern, 0, path, 0, flags) unless slash

    __fnmatch_dirs(pattern.split("/", -1), path.split("/", -1), flags)
  end

  def self.__fnmatch_dirs(patterns, parts, flags)
    until patterns.empty?
      if patterns[0] == "**" && patterns.size > 1
        rest = patterns.drop(1)
        loop do
          return true if __fnmatch_dirs(rest, parts, flags)
          return false if parts.size <= 1 || (parts[0].start_with?(".") && flags & 4 == 0)

          parts = parts.drop(1)
        end
      end
      return false if parts.empty? || !__fnmatch_part(patterns[0], 0, parts[0], 0, flags)

      patterns = patterns.drop(1)
      parts = parts.drop(1)
    end
    parts.empty?
  end

  def self.__fnmatch_part(pattern, at, text, from, flags)
    escape = flags & 1 == 0
    fold = flags & 8 != 0
    return false if text[from] == "." && flags & 4 == 0 && from == 0 && at == 0 && ["*", "?", "["].include?(pattern[at])

    while at < pattern.size
      char = pattern[at]
      case char
      when "*"
        at += 1 while pattern[at] == "*"
        return true if at == pattern.size

        (from..text.size).each { |place| return true if __fnmatch_part(pattern, at, text, place, flags) }
        return false
      when "?"
        return false if from >= text.size
      when "["
        return false if from >= text.size

        at = __fnmatch_set(pattern, at + 1, text[from], escape, fold)
        return false unless at
      else
        if char == "\\" && escape && at + 1 < pattern.size
          at += 1
          char = pattern[at]
        end
        return false if from >= text.size || !(fold ? char.casecmp?(text[from]) : char == text[from])
      end
      at += 1
      from += 1
    end
    from == text.size
  end

  # the place of the ] of the set that has the character, else nil
  def self.__fnmatch_set(pattern, at, char, escape, fold)
    negated = ["!", "^"].include?(pattern[at])
    at += 1 if negated
    found = false
    first = true
    char = char.downcase if fold
    while first || pattern[at] != "]"
      first = false
      at += 1 if pattern[at] == "\\" && escape
      low = pattern[at]
      return nil if low.nil?

      high = low
      if pattern[at + 1] == "-" && pattern[at + 2] != "]" && at + 2 < pattern.size
        at += 2
        at += 1 if pattern[at] == "\\" && escape
        high = pattern[at]
        return nil if high.nil?
      end
      low, high = low.downcase, high.downcase if fold
      found = true if low <= char && char <= high
      at += 1
    end
    found == negated ? nil : at
  end
  private_class_method :__stat_of, :__braces, :__fnmatch, :__fnmatch_dirs, :__fnmatch_part, :__fnmatch_set
end

class IO
  def self.try_convert(value) = value.is_a?(IO) ? value : value.respond_to?(:to_io) ? value.to_io : nil
end

class Dir
  def self.home(user = nil)
    raise ArgumentError, "couldn't find HOME environment -- expanding '~'" if user.nil? && !ENV["HOME"]

    user.nil? ? ENV["HOME"] : File.expand_path("~#{user}")
  end
end

class StringIO
  def set_encoding_by_bom
    return nil unless string.b.start_with?("\xEF\xBB\xBF".b)

    self.pos = 3
    string.force_encoding(Encoding::UTF_8)
    Encoding::UTF_8
  end
end

# The collector's switches are kept and answered; the collector runs as it needs to
module GC
  def self.__super__count = GC.stat[:count]
  def self.__super__stress = @stress || false
  def self.__super__stress=(value)
    @stress = value
  end

  def self.__super__enable
    was = @disabled || false
    @disabled = false
    was
  end

  def self.__super__disable
    was = @disabled || false
    @disabled = true
    was
  end

  def self.__super__measure_total_time = @measure != false
  def self.__super__measure_total_time=(value)
    @measure = value ? true : false
  end

  def self.__super__auto_compact = false
  def self.__super__verify_internal_consistency = nil
end

module GC
  def self.__super__total_time = 0
  def self.__super__latest_compact_info = {considered: {}, moved: {}, moved_up: {}, moved_down: {}}
  def self.__super__config = {rgengc_allow_full_mark: true, implementation: "default"}
end

module Process
  def self.__super__maxgroups = 65_536
end

# CRuby's text of a Method, without the place of a method that the program defines (it is not kept)
class Method
  def __super__inspect; me = self
    who = me.receiver
    from = me.owner
    head = if from.singleton_class?
      "#{who.inspect}."
    elsif from == who.class
      "#{from}#"
    else
      "#{who.class}(#{from})#"
    end
    "#<Method: #{head}#{me.name}(#{Method.__parameters(me.parameters)})>"
  end

  def self.__parameters(list)
    texts = list.map do |kind, name|
      case kind
      when :req then name ? name.to_s : "_"
      when :opt then "#{name || "_"}=..."
      when :rest then "*#{name unless name == :*}"
      when :keyreq then "#{name}:"
      when :key then "#{name}: ..."
      when :keyrest then "**#{name unless name == :**}"
      when :nokey then "**nil"
      else "&#{name unless name == :&}"
      end
    end
    texts.last(3) == ["*", "**", "&"] ? [*texts[0...-3], "..."].join(", ") : texts.join(", ")
  end

  def __super__original_name; me = self; me.name; end
end

class UnboundMethod
  def __super__inspect; me = self; "#<UnboundMethod: #{me.owner}##{me.name}(#{Method.__parameters(me.parameters)})>"; end
  def __super__original_name; me = self; me.name; end
end

module Kernel
  def self.__super__block_given? = false
end

# (no Fiber scheduler can be set: every Fiber blocks)
def Fiber.__super__set_scheduler(scheduler)
  raise NotImplementedError, "a Fiber scheduler is not lowered yet" if scheduler
end
def Fiber.__super__current_scheduler = nil
def Fiber.__super__scheduler = nil
def Fiber.__super__blocking? = 1
def Fiber.__super__blocking(&block) = block.call(Fiber.current)

class Thread
  def self.ignore_deadlock = @ignore_deadlock || false
  def self.ignore_deadlock=(value)
    @ignore_deadlock = value ? true : false
  end
end
