- bc2cpp's LCF row flow also types `LCF.field(obj, :name, default)` reads, the
  rows an `Array2D#each` block receives, and literal chunk ids (`save[101]`),
  so those reads call the record class directly instead of the generic index
  helper. On the Wio this saves about 3 KB of code (104 B internal flash,
  2,976 B QSPI).
