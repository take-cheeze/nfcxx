# URI#merge, + and URI.join: RFC 3986's reference resolution (CRuby's merge and merge_path), and normalize and ==. CRuby's
# value (uri_merge.want): the pinned mruby has no URI
require "uri"
base = URI("http://a/b/c/d;p?q")
r = []
%w[g:h g ./g g/ /g //g ?y g?y #s g#s g?y#s ;x g;x g;x?y#s . ./ .. ../ ../g ../.. ../../ ../../g
   ../../../g ../../../../g /./g /../g g. .g g.. ..g ./../g ./g/. g/./h g/../h g;x=1/./y g;x=1/../y].each do |ref|
  r << (base + ref).to_s
end
r << base.merge("").to_s << URI.join("http://a/b/c/d", "../e", "f?x").to_s << URI.join("http://a/x").to_s
r << URI.join("http://a/b/", URI("c")).to_s << base.merge(URI("https://z/")).to_s
r << URI("http://a/b?q#f").merge("#g").to_s << URI("http://u@a:8/b").merge("//c/d").to_s
r << URI("http://a/").merge("//c").port << URI("file:///a/b").merge("c").to_s
r << URI("HTTP://A.Example/").normalize.to_s << URI("http://a").normalize.path << URI("HTTP://A/").normalize.host
r << (URI("http://a") == URI("http://A/")) << (URI("http://a/") == URI("https://a/")) << (URI("http://a") == "http://a")
r << (URI("http://a/b") != URI("http://a/c")) << (URI("http://a/b") == URI("http://a/b")) << [URI("http://x")].include?(URI("HTTP://x/"))
m = URI("http://a/b/c")
r << m.merge!("d").to_s << m.to_s << m.merge!("d").inspect
r
