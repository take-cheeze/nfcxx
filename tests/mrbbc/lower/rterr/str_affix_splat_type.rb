# a splatted prefix that is not a String: TypeError
prefixes = ["a", 1]
"xyz".start_with?(*prefixes)
