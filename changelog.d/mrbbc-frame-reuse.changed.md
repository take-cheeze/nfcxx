mrbbc: a function whose frame is on the heap (any function with a block literal) hands the frame back at its exit when no
closure took it, for the next heap frame of its size (FRAME_REUSE, `mrbbc_frame_done`; `--no-frame-reuse` turns it off). In
the pinned Discourse world six heap frames of ten ended that way, and a page allocates about 8% fewer bytes. The runtime
also keeps a method's owner by number and whether an aliased entry is a module's copied def, which a `super` in a method
called through `alias_method` asked by a walk of the class's methods at every call (`ActiveSupport::SafeBuffer#<<` is 37%
faster in that world).
