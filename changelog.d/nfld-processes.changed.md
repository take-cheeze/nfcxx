- nfld writes a large output by several processes (`--threads=N`): 0.12 s rather than 0.25 s for a 64 MB program on 4 processors, with
  the same bytes. `-o /dev/null` no longer deletes the device.
