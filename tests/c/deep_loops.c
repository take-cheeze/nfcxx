/* EXPECT: 0 */
/* Eleven loops inside each other: the weight QBE gives a loop, ten times the outer one's, stays in an int. */
#define F(v) for (int v = 0; v < n; v++)
static int hits[4], n = 1;
int main(void) {
  int s = 0;
  F(v0) F(v1) F(v2) F(v3) F(v4) F(v5) F(v6) F(v7) F(v8) F(v9) F(v10) {
    hits[v10 & 3]++;
    s += hits[0];
  }
  return s == 1 ? 0 : 1;
}
