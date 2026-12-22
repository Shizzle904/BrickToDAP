/* gen BYTES FRAMES : numbered stereo frames.  chk BYTES RATE : every frame must follow the last. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int c,char**v){
  int b=atoi(v[2]); unsigned char f[8]; static char ob[1<<16];
  if(!strcmp(v[1],"gen")){ unsigned long n,N=strtoul(v[3],0,0); setvbuf(stdout,ob,_IOFBF,sizeof ob);
    for(n=1;n<=N;n++){ unsigned long l=n, r=b==2?((n>>16)^0x5a5a):~n; memcpy(f,&l,b);memcpy(f+b,&r,b); if(fwrite(f,2*b,1,stdout)!=1)return 1;} return fflush(stdout)!=0; }
  static char ib[1<<15]; setvbuf(stdin,ib,_IOFBF,sizeof ib); double rate=atof(v[3]),t0=0,t1=0; unsigned long prev=0,got=0,zero=0,gaps=0,lost=0,bad=0,first=0; unsigned long mask=b==4?0xffffffffUL:(1UL<<(8*b))-1;
  while(fread(f,2*b,1,stdin)==1){ unsigned long l=0,r=0,n; memcpy(&l,f,b);memcpy(&r,f+b,b);
    if(!l&&!r){zero++;continue;}
    if(b==2)n=l|((r^0x5a5a)<<16); else {n=l; if((~l&mask)!=r){bad++;continue;}}
    if(!(got&1023))t1=now(); if(!got){t0=t1;first=n;} else if(n!=((prev+1)&(b==2?0xffffffffUL:mask))){gaps++; if(n>prev)lost+=n-prev-1; if(gaps<4)printf("   gap after %lu -> %lu\n",prev,n);} prev=n;got++; }
  printf("   frames=%lu first=%lu last=%lu silent=%lu gaps=%lu lost=%lu corrupt=%lu rate=%.0f  %s\n",got,first,prev,zero,gaps,lost,bad,t1>t0?(got)/(t1-t0):0,(got>rate&&!gaps&&!bad)?"PASS":"FAIL");
  return !(got>rate&&!gaps&&!bad);
}