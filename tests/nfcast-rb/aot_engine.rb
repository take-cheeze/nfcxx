# The engine of aot_test.cpp: lowered with --module=0,0, compiled to C and linked into the host (AOT_MODULE).
class Window
  attr_accessor :width
  def initialize(width = 10)
    @width = width
    refresh
  end
  def refresh = @drawn = "engine"
  def describe = "#{self.class}:#{@width}:#{@drawn}:#{label}"
  def label = "plain"
  def twice
    out = []
    out << yield(1)
    out << yield(2)
    out
  end
end
$count = 100
:engine_ready
