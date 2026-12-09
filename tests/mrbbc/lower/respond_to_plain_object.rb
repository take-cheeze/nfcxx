# respond_to? on an instance of a plain program class: a builtin name of another class (IO's read and write, Method's
# owner, Array's sum) is false for it; its own, inherited and singleton (def obj.x) methods are true
class Perms
  attr_reader :values

  def initialize(*names)
    @values = names.map(&:to_s)
    @values.each do |name|
      raise ArgumentError, "taken: #{name}" if respond_to?(name, true)
    end
  end
end

class Sub < Perms
  def extra = 1
end

pr = Perms.new(:read, 'write', :owner)
puts pr.respond_to?(:read), pr.respond_to?('write'), pr.respond_to?(:owner), pr.respond_to?(:values), pr.respond_to?(:admin)
s = Sub.new
def s.read = 2
puts s.respond_to?(:read), s.respond_to?(:write), s.respond_to?(:extra), s.respond_to?(:values), s.respond_to?(:sum, true)
begin
  Perms.new(:extra, :values)
rescue ArgumentError => e
  puts e.message
end
Sub.new.respond_to?(:read)
