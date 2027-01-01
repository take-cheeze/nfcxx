# CORE_REDEF: define_method of a literal name that the reopened core class has (Integer#times).
class Integer
  define_method(:times) { 7 }
end
3.times
