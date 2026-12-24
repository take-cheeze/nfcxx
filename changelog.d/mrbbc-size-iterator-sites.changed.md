- mrbbc (size builds): iterator calls of one shape share a function, and on Thumb an `attr_*` method is a dispatch table entry
  without a function of its own. The Wio build of rpg-maker-clone is about 14 KB smaller than without the two.
