- mrbbc: a self call in a class with subclasses is bound direct when the name has one definition, and
  `-DMRBBC_FAST_SEND=entries` caches the shared send sites' lookups by receiver class. A native method call of up to four
  arguments no longer allocates.
