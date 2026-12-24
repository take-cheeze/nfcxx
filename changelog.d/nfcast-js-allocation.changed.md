- nfcast-js: objects are cheaper to make and to free: an object literal's properties are in the object's own block, and
  freed blocks are used again by size and given back to the C library when they are not needed. Named properties are found
  by an object's list of keys (shapes), on prototype chains too, without the run-to-run differences that the first version
  of that cache had. Numbers in `docs/notes/nfcast-js.md`, "Speed" and "Ahead of time".
