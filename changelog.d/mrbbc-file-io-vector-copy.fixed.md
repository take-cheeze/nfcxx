- mrbbc: the runtime's methods of a File read whole (`getbyte`, `read`, `seek`, ...) read a rooted copy of their
  argument vector, so a call that passes its registers (the receiver's register is the result's) gets the File, not the
  value just written. A native hook reads its arguments before it writes the result (`MrbbcNativeHook`).
