# start_with?(*prefixes) and end_with?(*suffixes) with a splat (an empty one is false), of a String and of a Symbol's name
# (CRuby's Symbol#start_with?), as Discourse's local_store.rb, hotlinked_media.rb and file_helper.rb call them; squeeze and
# squeeze! of character sets (a multi-byte character is one character), and codepoints.
dirs = ["/a", "/b"]
bases = ["http://", "https://", "www."]
sufs = %w[_url _id].map { |s| s }
none = []
path = "/b/c/d"
r = []
r << path.start_with?(*dirs.map { |d| d + "/" })
r << "/c".start_with?(*dirs)
r << "https://x".start_with?(*bases)
r << "ftp://x".start_with?(*bases)
r << "image_url".end_with?(*sufs)
r << "image".end_with?(*sufs)
r << "x".start_with?(*none)
r << :image_id.end_with?(*sufs)
r << :abc.start_with?("a", "x")
r << "filename.PDF".downcase.end_with?(*%w[pdf png].map { |ext| ".#{ext}" })
s = "a  b\n\n  c"
r << s.gsub(/\n/, " ").squeeze(" ")
r << "aaabbbccc  ddd".squeeze
r << "aaabbbccc  ddd".squeeze("a-b")
r << "aaabbbccc".squeeze("a-c", "^b")
r << "ééaa".squeeze.codepoints
r << "ééaa".squeeze("^a").codepoints
t = +"my--tag---x"
r << t.squeeze!("-")
r << t
r << "abc".squeeze!("-")
r << "héllo\u{1F600}".codepoints
r << "ab".b.codepoints
r << "".codepoints
r
