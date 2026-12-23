// wdt <s>: starts the hardware watchdog for s seconds and leaves it running; wdt 0: stops it
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/watchdog.h>
int main(int c,char**v){ int f=open("/dev/watchdog0",O_WRONLY),t=c>1?atoi(v[1]):0; if(f<0){perror("wdt");return 1;} if(!t){write(f,"V",1);close(f);puts("wdt stopped");return 0;} ioctl(f,WDIOC_SETTIMEOUT,&t); write(f,".",1); close(f); printf("wdt %d s\n",t); return 0; }
