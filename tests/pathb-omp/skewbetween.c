// collapse over loops with something else between them, whose bounds depend on the loops outside: each nest runs with and without the directive.
#include <stdio.h>
int e=0;
void f0(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=2;i<4;i+=3){ int t0=i*3+0; for(int j=2*i-1;j<1*i+2;j+=3){ int t1=j*3+1+t0; for(int k=1*i+2;k<-1*i+0;k+=3){ int t2=k*3+2+t1; for(int m=1*k+1;m<4;m+=3){ n++; h+=(unsigned)(i*7+j*49+k*343+m*2401+t2*11)*(unsigned)(n0+1); } } } } a=n;b=h;n=0;h=0;
#pragma omp parallel for simd collapse(4) reduction(+:n,h) num_threads(3)
for(int i=2;i<4;i+=3){ int t0=i*3+0; for(int j=2*i-1;j<1*i+2;j+=3){ int t1=j*3+1+t0; for(int k=1*i+2;k<-1*i+0;k+=3){ int t2=k*3+2+t1; for(int m=1*k+1;m<4;m+=3){ n++; h+=(unsigned)(i*7+j*49+k*343+m*2401+t2*11)*(unsigned)(n0+1); } } } }  if(a!=n||b!=h){e++;printf("f0 %ld %ld %u %u\n",a,n,b,h);} }
void f1(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=3;i>2;i-=1){ int t0=i*3+0; for(int j=1;j<1;j+=2){ int t1=j*3+1+t0; for(int k=-2;k<2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel masked reduction(+:n,h)
#pragma omp taskloop collapse(3) reduction(+:n,h) num_tasks(6)
for(int i=3;i>2;i-=1){ int t0=i*3+0; for(int j=1;j<1;j+=2){ int t1=j*3+1+t0; for(int k=-2;k<2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f1 %ld %ld %u %u\n",a,n,b,h);} }
void f2(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=1;i<=1;i+=1){ int t0=i*3+0; for(int j=1;j>0;j-=1){ int t1=j*3+1+t0; for(int k=-2;k<1*i+1;k+=1){ int t2=k*3+2+t1; for(int m=2*j-2;m>1*j-2;m-=1){ n++; h+=(unsigned)(i*7+j*49+k*343+m*2401+t2*11)*(unsigned)(n0+1); } } } } a=n;b=h;n=0;h=0;
#pragma omp parallel num_threads(3)
{ int zz=0; (void)zz;
#pragma omp for collapse(4) reduction(+:n,h) schedule(nonmonotonic:dynamic,2)
for(int i=1;i<=1;i+=1){ int t0=i*3+0; for(int j=1;j>0;j-=1){ int t1=j*3+1+t0; for(int k=-2;k<1*i+1;k+=1){ int t2=k*3+2+t1; for(int m=2*j-2;m>1*j-2;m-=1){ n++; h+=(unsigned)(i*7+j*49+k*343+m*2401+t2*11)*(unsigned)(n0+1); } } } } } if(a!=n||b!=h){e++;printf("f2 %ld %ld %u %u\n",a,n,b,h);} }
void f3(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=-2;i<2;i+=1){ int t0=i*3+0; for(int j=3;j>0;j-=3){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } } a=n;b=h;n=0;h=0;
#pragma omp parallel for collapse(2) reduction(+:n,h)  num_threads(5)
for(int i=-2;i<2;i+=1){ int t0=i*3+0; for(int j=3;j>0;j-=3){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } }  if(a!=n||b!=h){e++;printf("f3 %ld %ld %u %u\n",a,n,b,h);} }
void f4(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=-2;i<=5;i+=2){ int t0=i*3+0; for(int j=2;j<1*i+0;j+=1){ int t1=j*3+1+t0; for(int k=2;k<-1*i+2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel for collapse(3) reduction(+:n,h)  num_threads(5)
for(int i=-2;i<=5;i+=2){ int t0=i*3+0; for(int j=2;j<1*i+0;j+=1){ int t1=j*3+1+t0; for(int k=2;k<-1*i+2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f4 %ld %ld %u %u\n",a,n,b,h);} }
void f5(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=-1;i<=4;i+=2){ int t0=i*3+0; for(int j=1*i+3;j>1*i+0;j-=1){ int t1=j*3+1+t0; for(int k=1*i-2;k>2*i+2;k-=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel for simd collapse(3) reduction(+:n,h) num_threads(5)
for(int i=-1;i<=4;i+=2){ int t0=i*3+0; for(int j=1*i+3;j>1*i+0;j-=1){ int t1=j*3+1+t0; for(int k=1*i-2;k>2*i+2;k-=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f5 %ld %ld %u %u\n",a,n,b,h);} }
void f6(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=2;i<=1;i+=1){ int t0=i*3+0; for(int j=-2;j<2*i+0;j+=1){ int t1=j*3+1+t0; for(int k=2;k>-2;k-=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel for collapse(3) reduction(+:n,h) schedule(dynamic,1) num_threads(4)
for(int i=2;i<=1;i+=1){ int t0=i*3+0; for(int j=-2;j<2*i+0;j+=1){ int t1=j*3+1+t0; for(int k=2;k>-2;k-=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f6 %ld %ld %u %u\n",a,n,b,h);} }
void f7(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=1;i<=5;i+=1){ int t0=i*3+0; for(int j=1*i+0;j<=1;j+=2){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } } a=n;b=h;n=0;h=0;
#pragma omp parallel masked reduction(+:n,h)
#pragma omp taskloop collapse(2) reduction(+:n,h) num_tasks(7)
for(int i=1;i<=5;i+=1){ int t0=i*3+0; for(int j=1*i+0;j<=1;j+=2){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } }  if(a!=n||b!=h){e++;printf("f7 %ld %ld %u %u\n",a,n,b,h);} }
void f8(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=2;i<5;i+=1){ int t0=i*3+0; for(int j=4;j>-2;j-=3){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } } a=n;b=h;n=0;h=0;
#pragma omp parallel for simd collapse(2) reduction(+:n,h) num_threads(3)
for(int i=2;i<5;i+=1){ int t0=i*3+0; for(int j=4;j>-2;j-=3){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } }  if(a!=n||b!=h){e++;printf("f8 %ld %ld %u %u\n",a,n,b,h);} }
void f9(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=2;i<=2;i+=1){ int t0=i*3+0; for(int j=2*i-1;j<=2;j+=1){ int t1=j*3+1+t0; for(int k=2*j-2;k<2;k+=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel masked reduction(+:n,h)
#pragma omp taskloop collapse(3) reduction(+:n,h) num_tasks(3)
for(int i=2;i<=2;i+=1){ int t0=i*3+0; for(int j=2*i-1;j<=2;j+=1){ int t1=j*3+1+t0; for(int k=2*j-2;k<2;k+=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f9 %ld %ld %u %u\n",a,n,b,h);} }
void f10(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=1;i<=4;i+=3){ int t0=i*3+0; for(int j=2*i+2;j<1*i+3;j+=1){ int t1=j*3+1+t0; for(int k=-1;k<=2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp simd collapse(3) reduction(+:n,h)
for(int i=1;i<=4;i+=3){ int t0=i*3+0; for(int j=2*i+2;j<1*i+3;j+=1){ int t1=j*3+1+t0; for(int k=-1;k<=2;k+=1){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } }  if(a!=n||b!=h){e++;printf("f10 %ld %ld %u %u\n",a,n,b,h);} }
void f11(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=4;i>-1;i-=2){ int t0=i*3+0; for(int j=1*i+1;j>2*i+0;j-=1){ int t1=j*3+1+t0; for(int k=1;k<2;k+=3){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel num_threads(3)
{ int zz=0; (void)zz;
#pragma omp for collapse(3) reduction(+:n,h) schedule(dynamic,1)
for(int i=4;i>-1;i-=2){ int t0=i*3+0; for(int j=1*i+1;j>2*i+0;j-=1){ int t1=j*3+1+t0; for(int k=1;k<2;k+=3){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } } if(a!=n||b!=h){e++;printf("f11 %ld %ld %u %u\n",a,n,b,h);} }
void f12(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=3;i>1;i-=1){ int t0=i*3+0; for(int j=-2;j<2;j+=1){ int t1=j*3+1+t0; for(int k=2;k<3;k+=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } a=n;b=h;n=0;h=0;
#pragma omp parallel num_threads(3)
{ int zz=0; (void)zz;
#pragma omp for collapse(3) reduction(+:n,h) schedule(static,2)
for(int i=3;i>1;i-=1){ int t0=i*3+0; for(int j=-2;j<2;j+=1){ int t1=j*3+1+t0; for(int k=2;k<3;k+=2){ n++; h+=(unsigned)(i*7+j*49+k*343+t1*11)*(unsigned)(n0+1); } } } } if(a!=n||b!=h){e++;printf("f12 %ld %ld %u %u\n",a,n,b,h);} }
void f13(void){ long n=0,a; unsigned h=0,b; int n0=2; for(int i=-2;i<=4;i+=2){ int t0=i*3+0; for(int j=1*i-1;j<=1*i+1;j+=1){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } } a=n;b=h;n=0;h=0;
#pragma omp parallel num_threads(3)
{ int zz=0; (void)zz;
#pragma omp for collapse(2) reduction(+:n,h) schedule(dynamic,1)
for(int i=-2;i<=4;i+=2){ int t0=i*3+0; for(int j=1*i-1;j<=1*i+1;j+=1){ n++; h+=(unsigned)(i*7+j*49+t0*11)*(unsigned)(n0+1); } } } if(a!=n||b!=h){e++;printf("f13 %ld %ld %u %u\n",a,n,b,h);} }
int main(void){f0();f1();f2();f3();f4();f5();f6();f7();f8();f9();f10();f11();f12();f13();puts(e?"BAD":"good");}
