class A
  def initialize
    @x = 1
  end
  def probe(n)
    [instance_variable_get(n), instance_variable_defined?(n)]
  end
end
a = A.new
a.instance_variable_set(:@y, 7)
n = :@y
[a.instance_variable_get(n), a.instance_variable_get("@x"), a.instance_variable_defined?(:@z), a.instance_variable_defined?(n), a.instance_variable_get(:@nope), a.instance_variable_set("@w", 3), a.probe(:@x), a.probe(:@q)]
