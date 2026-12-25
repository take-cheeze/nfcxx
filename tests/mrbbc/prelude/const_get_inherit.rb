# Module#const_get and const_defined? with the inherit flag, also in a program with a const_get of its own
module A; X = 1; module B; Y = 2; end; end
class C; Z = 3; end
class D < C; W = 4; end
p A.const_get(:X, false), D.const_get("W", false), D.const_get(:Z, true), D.const_get(:Z)
[[D, :Z], [A, :String], [Object, :Nope], [A, "Nope"]].each do |mod, name|
  mod.const_get(name, false)
rescue NameError => e
  puts e.message
end
p Object.const_get(:A, false), A.const_get(:String)
module Schemes
  class << self
    ReservedChars = ".+-"
    EscapedChars = "\u01C0\u01C1\u01C2"
    def escape(name)
      name.upcase
    end
    def find(name) = const_get(escape(name), false)
    def register(name, klass) = const_set(escape(name), klass)
    def list = constants.map { |name| [name, const_get(name)] }.to_h
    def has?(name) = const_defined?(escape(name), false)
  end
end
class HTTP; end
Schemes.register("http", HTTP)
p Schemes.find("http"), Schemes.list, Schemes.has?("http"), Schemes.has?("nope")
class Other
  def self.const_get(name) = "other #{name}"
  def self.const_defined?(name) = true
end
p Other.const_get(:X), Schemes.find("http"), Schemes.has?("nope"), Object.const_get(:HTTP, false)
begin
  Schemes.find("nope")
rescue NameError => e
  p e.class
end
