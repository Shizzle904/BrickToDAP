/* pid 1 of the test VM: runs /test.sh and sends its output to QEMU through semihosting */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static long semi(long op, void *p){ register long x0 asm("x0")=op; register void *x1 asm("x1")=p;
  asm volatile("hlt #0xf000":"+r"(x0):"r"(x1):"memory","cc"); return x0; }
int main(void){
  static char b[4096]; int p[2], st; ssize_t n;
  mkdir("/proc",0755);mkdir("/sys",0755);mkdir("/dev",0755);mkdir("/tmp",0755);
  mount("proc","/proc","proc",0,0);mount("sysfs","/sys","sysfs",0,0);
  mount("devtmpfs","/dev","devtmpfs",0,0);mount("configfs","/sys/kernel/config","configfs",0,0);
  unsigned long o[3]={(unsigned long)":tt",4,3}; long h=semi(1,o);
  pipe(p);
  if(!fork()){ dup2(p[1],1);dup2(p[1],2);close(p[0]);close(p[1]); int z=open("/dev/null",O_RDONLY);dup2(z,0);
    char *e[]={"PATH=/bin:/usr/bin","HOME=/",0}; execle("/bin/sh","sh","/test.sh",(char*)0,e); _exit(127);}
  close(p[1]);
  while((n=read(p[0],b,sizeof b))>0){ unsigned long a[3]={h,(unsigned long)b,n}; semi(5,a); }
  wait(&st);
  unsigned long x[2]={0x20026,0}; semi(0x18,x); for(;;)pause();
}