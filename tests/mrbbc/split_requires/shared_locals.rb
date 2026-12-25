# its local variable is read after the require: the file stays whole
count = ORDER.size
require_relative 'independent'
ORDER << (count > 0)
