#include <stdio.h>
int main(void){ int q=5,l=0,x=9,s=0; int a[3]={1,2,3};
#pragma omp target simd firstprivate(q, a) lastprivate(l) reduction(+:s) map(tofrom:s, l) private(x)
 for(int i=0;i<10;i++){ x=i; a[1]=i; s+=x+q+a[0]; l=i+q; }
 printf("%d %d %d %d %d\n",q,l,x,s,a[1]);
#pragma omp target simd firstprivate(q)
 for(int i=0;i<10;i++) q=i;
 printf("%d\n",q); return 0;}
