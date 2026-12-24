// A pointer member extends no lifetime.
struct D { const int *p; };
int main(int n, char **) { D d{&static_cast<const int &>(n + 1)}; return *d.p; }
