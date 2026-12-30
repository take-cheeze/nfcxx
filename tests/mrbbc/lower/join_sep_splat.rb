# SPLAT_COUNTS: Array#join with its separator in a splat (refused before: lower/err/ had this program)
args = [", "]
none = []
[[1, 2].join(*args), [1, 2].join(*none)]
