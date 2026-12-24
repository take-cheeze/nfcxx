# ARY_INCLUDE's assumption broken by an alias: include? is given to Array as another name of a method of the program.
class Array
  def has_it(x) = [:aliased, x]
  alias include? has_it
end
def words(x) = %w[alpha beta].include?(x)
r = [words("beta"), [1, 2].include?(3)]
r
