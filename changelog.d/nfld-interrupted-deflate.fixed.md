nfld under CRuby: a `-gz` link no longer dies of `Zlib::DataError` when a signal interrupts a deflate where zlib is older
than 1.3 (ubuntu-22.04). The interrupted call was meant to be made again, but closing its stream raised there first.
