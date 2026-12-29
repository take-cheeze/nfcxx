// The kernel `lanes` of lanes.cu written by hand: the operations of lanes.h (lanes_ops.h) for one block.
#include "lanes_ops.h"
static void begin(const nfc_launch *l) { nl_tables_fill(l); }
static int block(const nfc_launch *l, const u32 *block3) {
  const u32 at = block3[0] * NL;
  nl_ex2_t ex2;
  nl_rcp_t rcp;
  if (!nl_tables_of(&ex2, &rcp, l)) return 0;
  lanes_ops((const u16 *)NFC_LDP(NFC_ARG(l, 0)) + at, (const u16 *)NFC_LDP(NFC_ARG(l, 1)) + at, (const u16 *)NFC_LDP(NFC_ARG(l, 2)) + at,
            (const u32 *)NFC_LDP(NFC_ARG(l, 3)) + 4 * block3[0], (u16 *)NFC_LDP(NFC_ARG(l, 4)) + LANES_H * at, (f32 *)NFC_LDP(NFC_ARG(l, 5)) + LANES_F * at,
            &ex2, &rcp);
  return 1;
}
NFC_NATIVES({"_Z5lanesPKtS0_S0_PKjPtPf", block, NL_TABLES_BYTES, begin});
