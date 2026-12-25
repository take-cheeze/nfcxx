# A send of a name that no method of the receiver answers is a NoMethodError (Arel's visitor rescues it and tries the superclass), and the
# name reaches method_missing
class Node; end
class Leaf < Node; end

class Visitor
  def visit(object)
    klass = object.class
    begin
      send(:"visit_#{klass.name}", object)
    rescue NoMethodError => e
      p e.name.to_s, e.receiver.equal?(self)
      raise if respond_to?(:"visit_#{klass.name}", true)
      klass = klass.superclass
      retry
    end
  end

  private

  def visit_Node(object) = "node #{object.class}"
end

class Ghost
  def method_missing(name, *args) = [name, args]
  def respond_to_missing?(*) = true
end

p Visitor.new.visit(Leaf.new)
class Station
  def self.method_missing(name, *args) = [:class, name, args]
  def self.respond_to_missing?(*) = true
end

[Ghost.new, Station].each do |receiver|
  %w[no some].each do |word|
    name = "#{word}_body"
    p receiver.public_send(name, 1), receiver.send(name.to_sym), receiver.__send__(name, 1, 2, 3)
    p receiver.send(*[name, 4])
  end
end
p Ghost.new.public_send(:known, 1), Ghost.new.public_send(:puts, 1), Station.public_send(:known), Ghost.new.send(:known)
p({ a: [1, [2]], [3] => nil }.flatten, { a: [1, [2]] }.flatten(2), { a: [1, [2]] }.flatten(-1), {}.flatten, { 1 => 2 }.flatten(0))
