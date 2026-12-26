// EXPECT: 42
// The bytes of a narrow string and character that are not UTF-8 are kept as they are, as gcc keeps them (oniguruma's EUC-JP tests).
#include <stdio.h>
int main(void) {
  static const char s[] = "§¢xˇ√(„Å", t[] = "cafÈ √©";
  static const unsigned char want[] = { 0xa4, 0xa2, 'x', 0xff, 0xc3, '(', 0xe3, 0x81, 0 }, late[] = { 'c', 'a', 'f', 0xe9, ' ', 0xc3, 0xa9, 0 };
  int bad = sizeof s != sizeof want || sizeof t != sizeof late || (unsigned char)'È' != 0xe9;
  for (unsigned i = 0; i < sizeof want; i++) bad |= (unsigned char)s[i] != want[i];
  for (unsigned i = 0; i < sizeof late; i++) bad |= (unsigned char)t[i] != late[i];
  printf("%d\n", bad);
  return bad ? 1 : 42;
}
