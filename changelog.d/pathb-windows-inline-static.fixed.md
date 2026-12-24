- Path B for Windows x64: a zero-initialized static of an inline function is in the section that g++ uses for it, so the object
  links with a g++ object that has the same function (`multiple definition` before).
