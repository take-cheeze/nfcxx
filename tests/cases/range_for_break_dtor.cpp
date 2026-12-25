// EXPECT: 0
// `break` out of a range-based for destroys the range and the iterators, once, as the end of the loop, `return` and `goto` do.
int live;
struct It { int i; It(int n):i(n){++live;} It(const It&o):i(o.i){++live;} ~It(){--live;} int operator*()const{return i;} It&operator++(){++i;return *this;} bool operator!=(const It&o)const{return i!=o.i;} };
struct R { R(){++live;} ~R(){--live;} It begin()const{return It(0);} It end()const{return It(5);} };
R make(){ return R(); }
int brk(){ int s=0; for(int x: make()){ if(x==2) break; s+=x;} return s; }
int cont(){ int s=0; for(int x: make()){ if(x==2) continue; s+=x;} return s; }
int ret(){ for(int x: make()){ if(x==2) return x;} return 0; }
int gt(){ for(int x: make()){ if(x==2) goto out;} out: return 0; }
int nest(){ for(int a: make()) { for(int x: make()){ if(x==2) break;} if(a==1) break;} return 0; }
int main() {
  int bad = 0;
  if (brk() != 1 || live != 0) bad |= 1;
  if (cont() != 8 || live != 0) bad |= 2;
  if (ret() != 2 || live != 0) bad |= 4;
  if (gt() != 0 || live != 0) bad |= 8;
  if (nest() != 0 || live != 0) bad |= 16;
  return bad;
}
