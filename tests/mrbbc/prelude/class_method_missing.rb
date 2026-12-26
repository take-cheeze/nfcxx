# A class answers respond_to? and call by its own respond_to_missing? and method_missing (a Rails engine)
class Rt
  ABS = %w(Rt En)
  class << self
    def instance = @instance ||= new
    def abstract? = ABS.include?(name)
    private
    def respond_to_missing?(name, _)
      return super if abstract?
      instance.respond_to?(name) || super
    end
    def method_missing(name, ...)
      if !abstract? && instance.respond_to?(name) then instance.public_send(name, ...) else super end
    end
  end
end
class En < Rt; def call(env) = [200, env]; def kw(a, k: 1) = [a, k]; end
class My < En; end
app = My
p app.respond_to?(:call)
p app.respond_to?(:zork)
p((app.call(3) rescue $!.message))
p((app.kw(1, k: 4) rescue $!.message))
p((app.zork rescue $!.class))
p En.respond_to?(:call)
def mt(app = nil, deprecated = nil, at: nil, **o) = (app, path = o.find { |k, _| k.respond_to?(:call) } if app.nil?; [app, path, app.respond_to?(:call)])
p mt(My, at: "/"), mt({ My => 1 }.keys[0])
class Mp; def mount(app = nil, dep = nil, as: 1, at: nil, **mapping, &block) = [app, dep, at, mapping, app.respond_to?(:call)]; end
x = Mp.new
p x.mount(::My, at: "z"), x.instance_exec { mount(::My, at: "z") }, x.instance_exec { mount My => "z" }
class Other; class << self; def method_missing(n, *a) = n == :call ? a : super; end; end

app = Other
p app.call(3)
