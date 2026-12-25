module ::Blog
  module Helper
    STOP = true
    def helped = [LIMIT, "é".bytes, self.class.name]
    puts "helper"
  end
end
