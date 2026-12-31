- nfld: the compiled linker maps the output file and relocates sections in place there, in place of building each slice in
  a String and writing it (x86-64; `--no-mmap-output-file` turns it off). Debug link 103 to 99 ms, PIE 75 to 68 ms.
- mrbbc runtime: `mrbbc_str_map_file`, a binary String whose bytes are a file mapped for writing: written in place by the
  process and its forked children, it cannot grow, a slice of it is a copy, and its end unmaps it.
