# Float#infinite? is 1 or -1 for an infinity and nil otherwise. (Integer#infinite? is not in this fixture: the pinned
# mruby answers false where CRuby answers nil.)
[(1.0 / 0).infinite?, (-1.0 / 0).infinite?, 2.5.infinite?]
