/* The C main of the Rust test (tests/poly/rust/main.rs): the program is linked by nfcxx, which brings the C++ runtime. */
int nfcpoly_rust_main(const char* lang);
int main(int argc, char** argv) { return nfcpoly_rust_main(argc > 1 ? argv[1] : "ast"); }
