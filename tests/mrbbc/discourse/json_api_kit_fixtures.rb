# frozen_string_literal: true

# The ActiveSupport methods the pinned lib/json_api_kit Name and VersionChange files call, beyond active_support_prelude.rb's,
# loaded by both the CRuby reference and the native build of tests/bc2cpp/mrbbc_discourse_json_api_kit.rb. Each behaves as
# ActiveSupport 8's does for the receivers the files and the entry give it.

# Enumerable#many? and #sole, on the Arrays the files call them on
class Array
  def many? = size > 1

  def sole
    case size
    when 1 then first
    when 0 then raise SoleItemExpectedError, 'no item found'
    else raise SoleItemExpectedError, 'multiple items found'
    end
  end
end

SoleItemExpectedError = Class.new(StandardError)

class Object
  # Object#try: with no name, yield the object; with a name, the method's result if the object answers it, else nil.
  # try(:arity) (Converter#arity's) calls arity by name rather than through public_send, which mrbbc lowers only for the
  # program's methods.
  def try(*args, &block)
    return yield(self) if args.empty?
    return unless respond_to?(args.first)

    receiver = self
    args == [:arity] ? receiver.arity : public_send(*args, &block)
  end

  def deep_dup = dup
end

class NilClass
  def try(*) = nil
end

class Symbol
  def deep_dup = self
end

class Integer
  def deep_dup = self
end

class Hash
  def deep_dup = to_h { |key, value| [key.deep_dup, value.deep_dup] }
end

class Array
  def deep_dup = map(&:deep_dup)
end

class String
  # String#pluralize(count): the word unless count is 1; the fixture knows the words the files pluralize
  def pluralize(count = nil)
    return self if count == 1

    "#{self}s"
  end
end
