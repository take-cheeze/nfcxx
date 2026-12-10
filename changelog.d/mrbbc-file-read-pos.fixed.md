- mrbbc: `getbyte`, `seek`, `pos=`, `readline` and `read(length)` on a File that `File.open` read whole move a read
  position instead of copying the rest of the file each time, so reading a file byte by byte is linear again.
