- nfld, mrbbc runtime: a mapped input file's pages are no longer all asked for when the file is opened (`MAP_POPULATE`); the
  processes that write the output have to ask for their own anyway. A debug link's read stage takes a sixth less
  processor time, a link 2 to 4 ms less (`docs/notes/nfld.md`).
