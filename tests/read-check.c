// every 4 KiB page of the file holds its own number; random O_DIRECT reads from several threads, wrong pages are reported
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
static int fd,sec; static long pages; static volatile long reads,bad,np;
static void fill(uint64_t*q,uint64_t i){ for(int j=0;j<512;j++) q[j]=i<<16|j; }
static void*work(void*a){ unsigned s=(uintptr_t)a*7919+time(0); void*b; posix_memalign(&b,4096,65536); time_t e=time(0)+sec;
 while(time(0)<e){ int n=(rand_r(&s)%4)?1:1+rand_r(&s)%16; long i=(((long)rand_r(&s)<<8)^rand_r(&s))%(pages-n); memset(b,0xee,n*4096); if(pread(fd,b,n*4096L,i*4096)!=n*4096L){ perror("read"); break; } __sync_fetch_and_add(&reads,1); __sync_fetch_and_add(&np,n);
  for(int k=0;k<n;k++){ uint64_t*q=(uint64_t*)b+k*512; int w=0; for(int j=0;j<512;j++) w+=q[j]!=((uint64_t)(i+k)<<16|j); if(w){ long c=__sync_add_and_fetch(&bad,1); if(c<12) printf("page %ld (%d of %d): %d words wrong, holds page %ld\n",i+k,k,n,w,(long)(q[0]>>16)); } } }
 return 0; }
int main(int c,char**v){ sec=atoi(v[2]); int t=atoi(v[3]); if(!strcmp(v[2],"make")){ pages=(long)t*256; fd=open(v[1],O_RDWR|O_CREAT|O_TRUNC,0600); uint64_t q[512]; for(long i=0;i<pages;i++){ fill(q,i); if(write(fd,q,4096)!=4096) return perror("write"),1; } fsync(fd); return 0; }
 fd=open(v[1],O_RDONLY|O_DIRECT); if(fd<0) return perror(v[1]),1; pages=lseek(fd,0,SEEK_END)/4096; pthread_t h[64]; for(long i=0;i<t;i++) pthread_create(h+i,0,work,(void*)(i+1)); for(int i=0;i<t;i++) pthread_join(h[i],0);
 printf("disk: %ld reads, %ld pages, WRONG %ld\n",reads,np,bad); return bad>0; }
