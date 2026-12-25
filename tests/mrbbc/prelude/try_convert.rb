# String.try_convert and its kin
class Str; def to_str = "s"; end
p String.try_convert("a"), String.try_convert(Str.new), String.try_convert(1), Array.try_convert([1]), Array.try_convert(1), Hash.try_convert({a: 1}), Hash.try_convert(nil), Regexp.try_convert(/a/), Regexp.try_convert("a")
