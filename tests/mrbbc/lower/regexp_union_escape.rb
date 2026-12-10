# Regexp.union of Regexps (as their to_s forms, flags kept) and Strings (escaped), of an Array, of one Regexp (itself) and
# of none; scanning with groups from several alternatives; and Regexp.escape
def all
  pats = [/%%/, /%\{([\w|]+)\}/, /\{\{(\w+)\}\}/]
  u = Regexp.union(pats)
  out = ['a %{x} {{y}} %% %{z|w}'.scan(u), Regexp.union(/ab/i, 'c.d').match?('ABx'), Regexp.union('c.d', 'e').match?('cxd')]
  out << Regexp.union('c.d').match?('c.d') << Regexp.union.match?('')
  r = /only/m
  out << Regexp.union(r).equal?(r) << Regexp.union(/a/m, /b/x).source
  out << Regexp.escape("a.b*c?(d)[e]{f}|g^h$ i-#\t\n")
  out
end

all
