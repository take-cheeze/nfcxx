# the Warning module: a warn put before it with extend
$stderr = $stdout
module Prefix
  def warn(message, category: nil)
    super("[#{category.inspect}] #{message}")
  end
end
Warning.extend(Prefix)
warn "one"
warn "two", category: :experimental
Warning.warn("three\n")
class Noisy
  def warn(text) = puts("own #{text}")
  def go = warn("x")
end
Noisy.new.go
