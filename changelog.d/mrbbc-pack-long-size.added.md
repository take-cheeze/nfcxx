mrbbc runtime: `-DMRBBC_PACK_LONG=4` makes the native-size `l!`, `L!`, `l_` and `L_` of `pack` and `unpack` 4 bytes
(8 by default), for programs written for 32-bit Windows: an RPG Maker script packs a structure for a DLL with
`pack('l!3')`.
