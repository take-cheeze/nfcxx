nfcast-rb: the passes that fold and substitute registers before building a function's nodes remove statements in one
pass instead of one `vector::erase` at a time, which was quadratic in a long body. Loading an RPG Maker XP game's 102
script sections into a World takes about 7% less time.
