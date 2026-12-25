# Time's Rationals: subsec and to_r, and a Rational as an instant (tzinfo's Timestamp.for_time)
t = Time.at(1_700_000_000, 123_456_789, :nsec).utc
p t.subsec, t.to_r, Time.at(5).subsec, Time.at(5).to_r, Time.at(-1, 250_000).to_r
p Time.at(0.1).subsec, Time.at(1.1).to_r, Time.at(2.5).subsec
p Time.at(t.to_i, t.subsec * 1_000_000) == t, Time.at(t.to_r) == t, Time.at(0, Rational(3, 2), :millisecond).nsec
p Time.at(Rational(-1, 4)).nsec, Time.at(Rational(-1, 4)).to_i, Time.at(Rational(1, 3)).nsec, Time.at(1, Rational(1, 3)).nsec
p (t + Rational(1, 2)).nsec, (t - Rational(1, 2)).to_i, (t + Rational(1, 2) - t)
u = Time.utc(2024, 2, 29, 12, 30, 15 + Rational(1, 4))
p u, u.subsec, Time.utc(2024, 2, 29, 12, 30, 15, Rational(5, 2)).nsec
p Time.new(2024, 1, 1, 0, 0, 1 + t.subsec, "+09:00").nsec
begin
  Time.at("1")
rescue TypeError => e
  p e.message
end
