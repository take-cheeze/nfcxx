# SPLAT_COUNTS: a String predicate with its argument in a splat (refused before: lower/err/ had this program)
a = ["b"]
two = %w[x c]
["abc".include?(*a), "abc".start_with?(*a), "abc".end_with?(*two), "abc".start_with?(*[])]
