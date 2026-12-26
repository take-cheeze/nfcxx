class Opts < Hash
  def method_missing(name, *args)
    s = name.to_s
    if s.end_with?("=")
      self[s.chomp("=").to_sym] = args.first
    else
      self[name]
    end
  end
  def respond_to_missing?(*) = true
end
class Inh < Opts
  def initialize(parent = nil) = parent ? super() { |h, k| parent[k] } : super()
end
class Base
  def self.config = @config ||= Inh.new
  def self.ext(...) = config.ext(...)
  def self.ext=(v)
    config.ext = v
  end
  def self.del(...)
    _ = config
    _.ext(...)
  rescue ::NoMethodError => e
    :err
  end
end
p Base.ext, Base.del
Base.ext = ".html"
p Base.ext, Base.del
args = []
p Base.config.ext(*args), Base.config.ext { 1 }, Base.config.ext(*args, **{})
class Definer
  def ext(*) = 1
end
