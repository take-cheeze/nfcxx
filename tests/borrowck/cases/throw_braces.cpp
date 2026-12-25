struct P { int x, y; };
static int caught(int n) { try { if (n) throw P{n, 2}; } catch (P &p) { return p.x + p.y; } return 0; }
int main() { return caught(3) - 5; }
