module Chat
  autoload :User, File.expand_path("chat/user.rb", __dir__)
  autoload :Thread, File.expand_path("chat/thread.rb", __dir__)
end
