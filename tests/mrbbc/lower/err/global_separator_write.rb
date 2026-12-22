# A program that writes $, (the separator a read gives nil for): refused, so no read can be stale.
$, = "-"
p [1, 2].join
