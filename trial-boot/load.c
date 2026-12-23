// load <Image> <initrd> <dtb> <stub_pa> <image_pa> <initrd_pa> <dtb_pa> [x]: kexec_load; with x it also reboots into it at once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/reboot.h>
#include <linux/kexec.h>
static struct kexec_segment s[4]; static int n;
static void add(const void *b, size_t l, unsigned long pa, size_t mem) { s[n].buf=(void*)b; s[n].bufsz=l; s[n].mem=(void*)pa; s[n].memsz=(mem+4095)&~4095UL; n++; }
static void *rd(const char *p, size_t *l) { FILE *f=fopen(p,"rb"); if(!f){perror(p);exit(1);} fseek(f,0,2); *l=ftell(f); rewind(f); void*b=malloc(*l); if(fread(b,1,*l,f)!=*l)exit(1); fclose(f); return b; }
int main(int c, char **v)
{
	if (c<8) return 2; size_t l; unsigned long st=strtoul(v[4],0,0), im=strtoul(v[5],0,0), in=strtoul(v[6],0,0), dt=strtoul(v[7],0,0);
	static unsigned int stub[1024]; /* ldr x0,dtb ; mov x1..x3,0 ; ldr x4,img ; br x4 */
	stub[0]=0x58000100; stub[1]=0xaa1f03e1; stub[2]=0xaa1f03e2; stub[3]=0xaa1f03e3; stub[4]=0x580000c4; stub[5]=0xd61f0080; memcpy(stub+8,&dt,8); memcpy(stub+10,&im,8);
	unsigned char *b=rd(v[1],&l); if(memcmp(b+56,"ARMd",4)) { puts("not an arm64 Image"); return 1; } unsigned long ms; memcpy(&ms,b+16,8); if(ms<l) ms=l;
	add(b,l,im,ms); add(stub,4096,st,4096);
	b=rd(v[3],&l); add(b,l,dt,l); b=rd(v[2],&l); add(b,l,in,l);
	/* kernel wants segments sorted and not overlapping */
	for(int i=0;i<n;i++) for(int j=i+1;j<n;j++) if(s[j].mem<s[i].mem){struct kexec_segment t=s[i];s[i]=s[j];s[j]=t;}
	for(int i=0;i<n;i++) printf("seg %p +%lx\n",s[i].mem,(long)s[i].memsz);
	if(syscall(SYS_kexec_load,st,(long)n,s,KEXEC_ARCH_AARCH64)) { perror("kexec_load"); return 1; }
	puts("kexec image loaded"); if(c>8) { sync(); reboot(0x45584543); perror("reboot"); return 1; } return 0;
}
