- nfld: the compiled linker's writers look a merged string's place up in a table that the merge made (`NfldCodec.strs_place`)
  instead of scanning the input section again in each process: a debug link's write stage is about 15% shorter.
