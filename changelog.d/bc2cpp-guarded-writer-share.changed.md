- bc2cpp: under `BC2CPP_TRUST_DECLARED`, a synthesized attr_writer that differs from a same-shape one only by its
  declared-ivar guard is a macro for that writer instead of its own function (`BC2CPP_GUARDED_WRITER_SHARE=0` turns it
  off).
