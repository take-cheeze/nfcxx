module Plugin
  KIND = :plugin
  class Provider
    def provide = "provider"
  end

  class Instance
    attr_reader :name, :path
    def initialize(name, path) = (@name, @path, @after = name, path, [])
    def enabled_setting(s) = @setting = s
    def after(&b) = @after << b
    def provider(value) = puts(value.provide)

    def activate!
      instance_eval File.read(path), path
      @after.map { |b| instance_eval(&b) }
    end
  end
end
q = Plugin::Instance.new("Blog", "#{__dir__}/plugin.rb")
p q.activate!
p Blog::Engine::NAME, Blog::Engine.at, Blog::Engine.new.helped, q.shout
p Plugin::Instance.new("x", "").respond_to?(:shout)
