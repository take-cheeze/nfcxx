- bc2cpp's LCF row flow also types `LCF::Array1D.blank_record(LCF::Schema::X)`
  rows (their reads and writes become direct calls), parameters declared as an
  LCF file class in RBS even when a caller passes an unproven value (optional
  `?LCF::Database?` ones too), and the rows of `(table || []).each`. On the Wio
  this saves 596 B of QSPI.
