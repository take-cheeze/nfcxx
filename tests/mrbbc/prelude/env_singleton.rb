# singleton methods of ENV and ARGV, which stay a table of strings and an Array
class << ENV
  def shout = "#{self["PATH"].nil? ? "no" : "has"} path"
  def pick(name) = self[name]
end
def ARGV.first_or(x) = ARGV.first || x
p ENV.shout, ENV.pick("NO_SUCH_NAME"), ENV.key?("PATH"), ARGV.first_or(3), ARGV.class, ARGV.size
h = { "a" => 1 }
begin
  h.shout
rescue NoMethodError => e
  p e.class
end
c = ENV.select { |k, _| k == "PATH" }
p c.size, c.class, c.respond_to?(:shout), ENV.respond_to?(:shout), ENV.to_h.class
# a constant name outside ASCII
module Names; end
Names.const_set("Aǂb", 5)
p Names.const_defined?("Aǂb", false), Names.const_get("Aǂb") == 5
