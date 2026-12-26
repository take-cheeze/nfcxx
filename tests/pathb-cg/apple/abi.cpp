// The calling convention of macOS between Path B and clang (apple/abi.c): small arguments on the stack have their own size, and an
// aggregate that is aligned on 16 bytes skips no register. tests/pathb-cg/cross.sh arm64_apple, amd64_apple.
#define L long,long,long,long,long,long,long,long
struct alignas(16) Q { long a, b; };
extern "C" int k(L,char a,short b,unsigned char c,bool d,int e,float f,signed char g);
extern "C" __attribute__((noinline)) int m(L,char a,short b,unsigned char c,bool d,int e,float f,signed char g){return a+b*2+c*3+d*4+e*5+(int)f*6+g*7;}
extern "C" short t(int x){return m(1,2,3,4,5,6,7,8,x,x*3,x+7,x>2,x,1.5f,-x)+k(1,2,3,4,5,6,7,8,x,-2,250,true,x,2.5f,x*2);}
typedef int (*F)(L,signed char,short,bool);
extern "C" int u(F f,int x){return f(1,2,3,4,5,6,7,8,x,x,x);}
extern "C" int q(int a, Q s, unsigned short c) { return a + (int)s.a * 3 + (int)s.b * 5 + c; }
extern "C" int w(int a, Q s, short c);
extern "C" int r(int a) { Q s{a, a * 2L}; return w(a + 1, s, a * 70000); }
