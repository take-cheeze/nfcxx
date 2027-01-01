A program lowered for size (`mrbbc_lower --compact`, the default from 20000 bodies), without static constant slots or
with source positions runs its most common runtime calls faster: `new` of a plain class, an instance variable's first
set, a Struct member's read, a block's entry, a constant's read by symbol index, and a raise, whose backtrace Strings
are now made when the backtrace is first read.
