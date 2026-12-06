# a lambda of one parameter given to map of a blockless each_with_index gets the two values (CRuby's ArgumentError)
%w[x y].each_with_index.map(&->(x) { x })
