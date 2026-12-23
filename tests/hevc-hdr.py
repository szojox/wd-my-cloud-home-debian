# annex-B HEVC -> v4l2-ctl --stream-from-hdr file, one access unit per chunk
import re,struct,sys
d=open(sys.argv[1],'rb').read(); p=[m.start() for m in re.finditer(b'\0\0\1',d)]; p=[x-1 if x and d[x-1]==0 else x for x in p]+[len(d)]
au=[];cur=b''
for a,b in zip(p,p[1:]):
    n=d[a:b]; o=4 if n[:4]==b'\0\0\0\1' else 3; t=(n[o]>>1)&63; first=t<32 and n[o+2]&0x80
    if (first or t in(32,35)) and cur and hv: au.append(cur); cur=b''; hv=False
    if not cur: hv=False
    cur+=n; hv=hv or t<32
au.append(cur); open(sys.argv[2],'wb').write(b''.join(struct.pack('>II',0x72646856,len(x))+x for x in au)); print(len(au),'AU')
