// EXIT: 3
// DIAG: refused: manipulator argument must name a library function directly
// A manipulator held in a variable is no function the checker can name, even if it is std::endl.
#include <iostream>
int main() {
  std::ostream &(*m)(std::ostream &) = std::endl<char, std::char_traits<char>>;
  std::cout << m;
  return 0;
}
