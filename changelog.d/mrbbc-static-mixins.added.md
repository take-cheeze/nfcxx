- mrbbc: `--static-mixins` says a computed send never includes, extends or prepends (the runtime raises if one does), so
  such a send with an argument (`x.__send__(op, y)`) no longer turns every direct static send off.
