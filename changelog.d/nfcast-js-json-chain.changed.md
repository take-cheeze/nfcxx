- nfcast-js: `JSON.parse` and `JSON.stringify` take about two thirds of the time. Getters and setters found through a prototype
  chain use the look-up cache, instructions remember the entry they used, and errors record their stack faster: a program of
  RPG Maker MV-style sprites executes a fifth fewer instructions.
- nfcast-js: a string indexed past its end (`"abc"[5]`) looks the index up in its prototypes.
