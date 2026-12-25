p Regexp.method_defined?(:-), Regexp.method_defined?(:+), Regexp.method_defined?(:source), Regexp.method_defined?(:=~), Array.method_defined?(:-), Array.method_defined?(:/), String.method_defined?(:-), Hash.method_defined?(:-), Symbol.method_defined?(:+), NilClass.method_defined?(:-), Object.method_defined?(:-), Regexp.method_defined?(:-, false)
module M
  def -(o) = :minus
end
Regexp.include(M)
p(/a/ - /b/)
p Regexp.method_defined?(:-)
