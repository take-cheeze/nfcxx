- `-fborrowck` checks more functions whole: it now works out what a helper does that walks memory from outside the function (`f->parent->vars`),
  returns `*this`, or leaves such a pointer in its argument, and it follows calls that return a class by value, null arguments, arrays of
  objects and bit-fields. In 14 large files of this repository the functions that are only partly checked went from 2509 to 1413. The
  check takes longer for it: about 1.6 times over 247 first-party files, with the changes to its speed in this release.
