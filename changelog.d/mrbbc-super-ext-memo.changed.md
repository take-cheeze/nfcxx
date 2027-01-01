mrbbc: a `super` in a module that an object extends keeps its answer for that object's extensions and method epoch, as a plain
instance's already did (a logger, its formatter and a view of the pinned Discourse world asked about a hundred times a page
round, each a walk of all ancestors). The CRuby layer's `rb_str_conv_enc` and `rb_str_export_to_enc` no longer call `encode`
by name: an ASCII string, and any string taken as binary, is a copy with the encoding, and other bytes return the string
itself, as CRuby does when the conversion fails (pg and oj asked this about 17,000 times a round there).
mrbbc: the runtime keeps a static symbol by the address a name came at, also when that is not the symbol table's own string
(a literal of the runtime or of a C extension); a hit compares the bytes, so a reused buffer is safe (SYM_ALIAS). The
Discourse world looked about 190,000 such names up by hash in a round of pages, most for instance variables read by name.
