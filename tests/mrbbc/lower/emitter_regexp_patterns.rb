# Regexp literals as case/in value patterns, alone and inside an array pattern. The .want is CRuby's.
def k(x) = case x
           in /^a+$/ then "as"
           else "no"
           end
def pair(x) = case x
              in [/b/, /c#{1}/] then "bc"
              else "no"
              end
result = [k("aa"), k("ab"), k(1), pair(["b", "c1"]), pair(["b", "d"])]
result
