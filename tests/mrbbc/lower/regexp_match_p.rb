# match? gives a boolean, and nil for a nil subject; match gives nil when there is no match, else a MatchData.
["cat".match?(/z/), /a/.match?("cat"), /a/.match?(nil), /a/ === nil, /a/ === :cat, /x/.match("cat"), "cat".match(/a/)[0]]
