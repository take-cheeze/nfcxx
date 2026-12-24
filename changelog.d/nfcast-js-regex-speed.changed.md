- nfcast-js: regular expressions are several times faster (on a long string `replace` about 30 times, `split` about 40): loops
  over one character run as one instruction, and the RegExp methods run natively while nobody has changed RegExp. A loop
  iteration that matches nothing no longer leaves its captures behind, and `lastIndex` inside a surrogate pair starts at
  the pair.
