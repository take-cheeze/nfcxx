# the private in force at the require is in the part that follows it: the file is cut before the private
class Hidden
  def shown = secret
  private

  require_relative 'independent_too'
  def secret = :secret
end
