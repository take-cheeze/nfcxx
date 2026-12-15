- **mrbbc gives a program class its instance variable layout before it has instances**: the lowering lists the names each
  class's methods (and its modules' and superclasses') set, and the class takes that layout when its body first runs, so
  its first instances get slots too. Under `--sym-ids` the layout is const data (two bytes a name). A name the layout
  lacks is still learned. An object that sets its variables out of its layout's order keeps them in place, with an order
  byte for each, instead of moving them all to its list, and an object's singleton methods and extends moved into that
  list, so an object is two pointers smaller. `--ivar-slot-hints` passes each ivar site's slot (faster, one more
  argument at every site). On the Wio Terminal build the map scene's heap shrinks from 159.8 KB to 151.7 KB.
