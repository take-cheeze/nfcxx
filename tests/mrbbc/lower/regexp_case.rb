# === of a Regexp tests a String (the when of a case): the first branch whose pattern matches its value.
def kind(s)
  case s
  when /^\d+$/ then 1
  when /^[a-z]+$/ then 2
  else 3
  end
end
[kind("123"), kind("abc"), kind("A1"), /^\d+$/ === "12x", /z/ === "xyz"].inspect
