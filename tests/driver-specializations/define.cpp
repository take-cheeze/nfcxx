template <class T> T h(int);
template <class T> struct S { static int v; int m() const; };
template <class T> int S<T>::v = 3;
template <> int h<int>(int) { return 1; }
template <> int S<int>::v = 4;
template <> int S<int>::m() const { return 5; }
template int S<char>::v;
