# OWN_MATCH: the last match ($~, $1, ...) of a method that reads it is its own: a method it calls, or a block method's yield
# loop, may match again. sub, gsub, scan and partition without a block set it in such a method (nil without a match). The .want
# is CRuby's: mruby has one last match for the program.
out = []
def clobber(s)
  s =~ /(z+)/
  s.sub(/(z)/, "y")
  $1
end
def quiet(s) = s.gsub(/(z)/, "y")
def plain(s)
  s =~ /(\w)-(\w)/
  clobber("azz")
  quiet("zz")
  [$1, $2, $~ && $~[0]]
end
out << plain("a-b") << plain("ab")
# a loop: each turn's match, and the one the next turn starts with
def loops(list)
  seen = []
  i = 0
  while i < list.size
    seen << $1
    list[i] =~ /(\d+)/
    clobber("z" * (i + 1))
    seen << $1
    i += 1
  end
  seen
end
out << loops(["x1", "none", "y22"])
# a block reads and sets the match of its method, whatever the block and the methods it calls do after
def blocks(list)
  first = list[0] =~ /(\w)$/ ? $1 : nil
  inner = list.map { |x| x =~ /^(\w)/; clobber("zzz"); $1 }
  [first, inner, $1]
end
out << blocks(["pq", "rs"])
def yielder
  "zzzz" =~ /(z)/
  yield
end
def through(s)
  s =~ /(.)$/
  yielder { clobber("z"); 1 }
  $1
end
out << through("ok")
# the methods without a block that set it
def forms(s)
  r = []
  s.sub(/(q)/, "") && r << $1
  "ab" =~ /(b)/; s.gsub(/(\d)/, "") && r << $1
  "ab" =~ /(b)/; s.scan(/(\d)/) && r << $1
  "ab" =~ /(b)/; s.dup.sub!(/(nope)/, "x"); r << $1
  "ab" =~ /(b)/; s.dup.gsub!(/(nope)/, "x"); r << $1
  "ab" =~ /(b)/; s.partition(/(\d)/); r << $1
  "ab" =~ /(b)/; s.rpartition(/(\d)/); r << $1
  "ab" =~ /(b)/; s.rindex(/([a-z])/); r << $1
  "ab" =~ /(b)/; s.gsub(/(q)/, "q" => "r"); r << $1
  "ab" =~ /(b)/; s[/(\d)/]; r << $1
  "ab" =~ /(b)/; t = s.dup; t[/(\d)/] = "z"; r << $1 << t
  r
end
out << forms("aq1b2") << forms("aq3")
# a name known only at run time: its match is the caller's too
def dynamic(s, name)
  "ab" =~ /(b)/
  s.send(name, /(\d)/)
  $1
end
out << dynamic("x7", :=~) << dynamic("x", :match) << dynamic("x8", :match?)
# a match kept over a raise and a rescue
def boom(s)
  s =~ /(z)/
  raise "boom"
end
def rescued(s)
  s =~ /(\w)$/
  begin
    boom("z")
  rescue RuntimeError
    clobber("z")
  end
  s =~ /^(\w)/
  boom("z") rescue nil
  s
end
out << rescued("uv")
def memo(s)
  s.sub!(/#\s*(\w+)/, "")
  found = $1
  return "none" if found.nil?
  found
end
"index" =~ /(\w+)/
out << memo(+"plain") << memo(+"# strict") << $1
out
