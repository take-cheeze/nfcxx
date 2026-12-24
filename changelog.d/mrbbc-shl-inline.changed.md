- mrbbc: `a << b` of two small integers is shifted in place when the value stays a small integer (`SHL_INLINE`, word
  layouts), and a send whose lookup found no method no longer calls the native dispatcher to learn that.
