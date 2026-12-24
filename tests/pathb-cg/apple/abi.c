// The C side of abi.cpp, compiled by clang.
#include <stdio.h>
#define L long,long,long,long,long,long,long,long
typedef struct __attribute__((aligned(16))) { long a, b; } Q;
int m(L,char a,short b,unsigned char c,_Bool d,int e,float f,signed char g);
#define P long p1,long p2,long p3,long p4,long p5,long p6,long p7,long p8
int k(P,char a,short b,unsigned char c,_Bool d,int e,float f,signed char g){return a+b*2+c*3+d*4+e*5+(int)f*6+g*7;}
static int v(P,signed char a,short b,_Bool c){return a+b*2+c*1000;}
short t(int);int u(void*,int);int q(int,Q,unsigned short);int r(int);
int w(int a,Q s,short c){return a+(int)s.a*3+(int)s.b*5+c*7;}
int main(){for(int x=-300;x<300;x+=37){
 int e=m(1,2,3,4,5,6,7,8,x,x*3,x+7,x>2,x,1.5f,-x), f=(char)x+(short)(x*3)*2+(unsigned char)(x+7)*3+(x>2)*4+x*5+6+(signed char)-x*7;
 short g=f+k(1,2,3,4,5,6,7,8,x,-2,250,1,x,2.5f,x*2); Q s={x,x*2};
 if(e!=f||t(x)!=g||u(v,x)!=v(1,2,3,4,5,6,7,8,x,x,x)||q(x,s,x*9)!=x+x*3+x*2*5+(unsigned short)(x*9)||r(x)!=w(x+1,s,x*70000)){printf("bad %d: %d %d %d %d\n",x,e,f,t(x),g);return 1;}}
 puts("ok");return 0;}
