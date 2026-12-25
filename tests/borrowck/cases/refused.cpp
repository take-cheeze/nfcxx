// A call with no contract: a note, and the rest of the function is checked (refused with NFCXX_BORROWCK_ASSUME=0).
int g(int);
int main() { return g(1) == 2 ? 0 : 1; }
