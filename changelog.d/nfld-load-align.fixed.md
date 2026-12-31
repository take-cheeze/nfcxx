- nfld: a PT_LOAD whose sections are aligned to more than a page has that alignment (an object of
  `__attribute__((aligned(16384)))`); with the page's, a position-independent program was placed where the object's address
  was not a multiple of it.
- nfld: in a `-static` link, `-lNAME` in `AS_NEEDED ( ... )` of an `INPUT` script is read, as the archive, in its place.
  It was skipped, so an archive later in the script defined names first: a static C++ link of nfcxx could end in
  duplicate symbols between its own runtime and `libstdc++.a`.
- nfld and `scripts/parallel_map.rb`: a link or a map of more than a few thousand pieces no longer waits forever on a machine
  where a new pipe holds less than 64 KiB (Linux gives one or two pages to a user who has many pipes open). The numbers of
  the pieces were all written to a pipe before a reader existed; they are now at most 4 KiB, several pieces to a number.
- nfld: an undefined symbol is reported once, with its first use, so that the twenty lines of a failed link name twenty
  symbols.
