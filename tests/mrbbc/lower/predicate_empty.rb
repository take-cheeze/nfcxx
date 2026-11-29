h = { a: 1 }
["".empty?, "x".empty?, "\x00".empty?, [].empty?, [nil].empty?, {}.empty?, { a: nil }.empty?, :"".empty?, :a.empty?, [].freeze.empty?, h.size, h.length]
