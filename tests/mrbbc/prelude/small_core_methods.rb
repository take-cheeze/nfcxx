# MatchData#length, Symbol#match, Rational#coerce
p "xay".match(/a(y)/).length, :ab.match(/b/)[0], :ab.match?(/z/), :ab.match("b").begin(0)
p Rational(1, 2).coerce(3), Rational(1, 2).coerce(1.5)
