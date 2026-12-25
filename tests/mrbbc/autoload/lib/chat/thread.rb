module Chat
  class Thread
    # Chat::User waits: it comes before ::User, which is there
    def owner = User.who
  end
end
