- Path B `-g`: code inlined from another file (a header, or another unit under `-flto`) keeps its file and lines in the line
  table. The emitter passed only the locations of a function's own file; the others now travel in `dbgloc`'s column and
  become `.loc` directives of their file in the assembly (`docs/notes/pathb-lto.md`, "Debug lines of inlined code").
