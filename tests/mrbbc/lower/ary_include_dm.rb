# ARY_INCLUDE's assumption broken by define_method: include? is defined on Array with a name the lowering reads off the call.
class Array
  define_method(:include?) { |x| [:defined, x] }
end
def words(x) = %w[alpha beta].include?(x)
r = [words("beta"), [1, 2].include?(3)]
r
