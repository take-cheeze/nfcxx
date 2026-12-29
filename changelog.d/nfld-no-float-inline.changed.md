- The compiled nfld is built without mrbbc's Float fast paths (it computes with Integers): a plain link is about 6% faster and the
  executable 8% smaller, with the same output.
