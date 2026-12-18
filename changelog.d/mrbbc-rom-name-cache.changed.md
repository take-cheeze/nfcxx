- **mrbrt:** `-DMRBBC_ROM_NAMES_BELOW=addr` lets the method cache keep any lookup (a miss too) of a name below that address,
  which is in the program's image. A table row is turned into its method entry without a `memset`.
