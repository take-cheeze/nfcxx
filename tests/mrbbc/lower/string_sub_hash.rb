# sub, gsub, sub! and gsub! with a Hash replacement: each match is replaced by the to_s of its value ("" for a missing key), with
# the default value or default proc of the Hash
CODES = { "a" => "1", "e" => :two, "n" => 3 }
def text = +"banane"
loud = Hash.new { |_h, k| k.upcase }
dots = Hash.new(".")
bang = text
none = text
r = [text.gsub(/[ae]/, CODES), text.sub(/[ae]/, CODES), text.gsub(/[abn]/, CODES), text.gsub(/x/, CODES), text.gsub("n", CODES),
     bang.gsub!(/[ae]/, CODES), bang, none.gsub!(/x/, CODES), none, text.sub!(/n/, CODES), text.gsub(/[ae]/, loud), text.gsub(/n/, dots),
     text.gsub(/x*/, { "" => "-" })]
r
