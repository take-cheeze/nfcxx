# =~ gives the byte index of the first match, or nil; a String with a Regexp argument is the subject of the match.
["cat" =~ /a/, /z/ =~ "cat", /a/ =~ "éa", nil =~ /a/, /a/ =~ "bab"]
