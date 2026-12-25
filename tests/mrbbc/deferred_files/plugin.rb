# frozen_string_literal: true
enabled_setting :blog
puts "plugin #{name} #{__FILE__.split('/').last}"

module ::Blog
  PLUGIN_NAME = "blog"
  LIMIT = 4
end

p(require_relative("lib/engine"))
p(require_relative "lib/engine.rb")

def shout = "#{name}!"
after { ::Blog::Engine.include(::Blog::Helper); %w[lib/helper].each { |f| p require_relative(f) }; [shout, KIND] }

# (a class of the instance's singleton class, as discourse-apple-auth's)
class Authenticator < ::Plugin::Provider
  def provide = "#{super} of #{KIND}"
end

provider Authenticator.new
