// The call of a function that the checker knows nothing of does not hide the use of a dead local after it.
int g(int);
int main() {
  int *p;
  { int gone = g(1); p = &gone; }
  return *p + g(2);
}
