// A call with no contract that is given a local's address: a note, and the rest of the function is checked (refused with
// NFCXX_BORROWCK_ASSUME=0).
int g(int *);
int main() { int x = 1; return g(&x) == 2 ? 0 : 1; }
