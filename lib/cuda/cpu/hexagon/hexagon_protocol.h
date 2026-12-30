/* The commands between the host's runtime (lib/cuda/cpu/runtime.cpp) and the DSP's side (skel.c); the layout is in skel.c. */
#ifndef NFCXX_HEXAGON_PROTOCOL_H
#define NFCXX_HEXAGON_PROTOCOL_H
#define NFC_CMD_MAGIC 0x444d4343u   /* "CCMD" */
#define NFC_IO_BYTES (64u << 10)    /* the size of a run's input and of its output */
#define NFC_PRINT_BYTES (64u << 10) /* of what the kernels print, the last ones (a ring) */
enum {
  NFC_OP_INFO = 1,   /* module -> its kernels and variables; 0xffffffff -> the number of modules, NFC_IO_BYTES */
  NFC_OP_ALLOC,      /* bytes -> address */
  NFC_OP_FREE,       /* address */
  NFC_OP_WRITE,      /* address, bytes, the data */
  NFC_OP_READ,       /* address, bytes -> the data */
  NFC_OP_FILL,       /* address, value, bytes */
  NFC_OP_COPY,       /* to, from, bytes */
  NFC_OP_LAUNCH,     /* module, kernel, grid x y z, block x y z, dynamic shared bytes, argument bytes, the arguments -> microseconds (u64),
                        the blocks that a kernel written by hand did, 1 when the launch had such a kernel, the bytes that kernels
                        had printed before the launch and after it, the address of the ring that has them */
  NFC_OP_RESET       /* all device memory is given back: a client's first word, since the one before it may have been killed */
};
#endif
