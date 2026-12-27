- mrbbc: a heap over 32 MB is collected after as many new bytes as it has live ones plus 64 MB, instead of three times the live
  ones. The Discourse process takes about 830 MB instead of 1,380, at about the same speed.
