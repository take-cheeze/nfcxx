# a def, a visibility word and attr_* in a begin, rescue or ensure clause of a block (a concern's `included do`)
class C; end
C.class_eval do
  begin
    def a = 1
    private
    def b = 2
  rescue NameError
    def c = 3
  end
  def d = 4
end
p C.new.a, C.private_instance_methods(false).sort
D = Class.new do
  private
  begin
    raise "x"
  rescue RuntimeError
    def e = 5
    public
    begin
      def f = 6
      attr_reader :g
      raise ArgumentError
    rescue ArgumentError
      def h = 7
      protected
    end
    def i = 8
  ensure
    def j = 9
  end
  def k = 10
end
p D.instance_methods(false).sort, D.public_instance_methods(false).sort, D.private_instance_methods(false).sort, D.protected_instance_methods(false).sort
p D.new.f, D.new.h
