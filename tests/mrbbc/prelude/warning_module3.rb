# the Warning module: a warn of its own, which Kernel#warn calls
module Warning
  def self.warn(message, category: nil)
    puts "caught #{message.inspect} #{category.inspect}"
  end
end
warn "one"
warn "two", "three", category: :experimental
Warning.warn("four\n")
