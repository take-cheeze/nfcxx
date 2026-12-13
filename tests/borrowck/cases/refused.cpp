// A call with no contract: the checker refuses the function (a note), and the program is built unchecked.
int g(int);
int main() { return g(1) == 2 ? 0 : 1; }
