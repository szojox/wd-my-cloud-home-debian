# Creates the boot table and simulates the boot loader (logic read from its code) for both slots.
# slotb.py <backup: p1.img...p7.img> <new files> <output>       factory disk: adds slot B entries, Android stays in slot A
# slotb.py --empty <new files> <output>                         empty disk: Debian in both slots, no Android
# slotb.py --replace <p1.img p2.img p3.img p5.img> <new files> <output>   disk without Android: replaces slot B only
# slotb.py --rollback <p1.img p2.img p3.img p5.img> <saved p1.img p4.img p6.img p8.img> <output>   the same disk: slot B as it was saved, slot A as it is now
# slotb.py --spare <p1.img p4.img p6.img p8.img> <output>       Android's slot A becomes a copy of slot B; also writes the files for it
# New files: kernel-b.img, dtb-b.img, initramfs-disk.img (and initramfs-a.img). Output: fw_table-b.bin
import gzip,struct,sys,zlib
a=sys.argv[1:]; MODE=a.pop(0)[2:] if a and a[0].startswith('--') else 'factory'
assert MODE in ('factory','empty','replace','rollback','spare') and len(a)==(2 if MODE in ('empty','spare') else 3), 'usage: see the top of this file'
W=None if MODE=='empty' else a.pop(0); P,O=(None,*a) if MODE=='spare' else a; rd=lambda p:open(p,'rb').read()
SEC={2:2048,3:67584,4:133120,5:198656,6:200704,7:202752,8:210944}; LIM={2:32<<20,3:32<<20,4:32<<20,5:1<<20,6:1<<20,7:4<<20,8:32<<20}
AK,AD,AR=0x03000000,0x01f00000,0x02200000                       # kernel, DTB and initramfs addresses in RAM
if P and MODE!='rollback': kern,dtb,rfs=rd(P+'/kernel-b.img'),rd(P+'/dtb-b.img'),rd(P+'/initramfs-disk.img')
u32=lambda b,o:struct.unpack_from('<I',b,o)[0]
def entry(t,o,kind,addr,n,d): struct.pack_into('<BBIIIIII6s',t,o,kind,0x80,0,addr,SEC[n]*512,len(d),(len(d)+511)//512*512,sum(d)&0xffffffff,b'\0'*6)
def checksum(t): return sum(t[12:0x20+u32(t,0x18)+u32(t,0x1c)])&0xffffffff
def places(t): return {t[o]:o for o in range(0xe0,0xe0+u32(t,0x1c),32)}      # file type -> its entry
GOLD={0x1f,0x20,0x21,0x22,0x25}                                              # factory entries that stay in the table, never used here
def for_slot_a(rfs): # the same initramfs with /etc/slot = A, added as a second archive (the kernel unpacks both)
    old=zlib.decompress(rfs,31); assert b'no-android' in old,'the initramfs in slot B is too old: it does not know disks without Android. First install a new kernel package (update-kernel)'
    assert len(old)%4==0; pad=lambda b:b+bytes(-len(b)%4); new=b''
    for name,mode,d in ((b'etc/slot',0o100644,b'A\n'),(b'TRAILER!!!',0,b'')):
        new+=pad(b'070701'+b''.join(b'%08X'%x for x in (0,mode,0,0,1,0,len(d),0,0,0,0,len(name)+1,0))+name+b'\0')+pad(d)
    z=gzip.compress(old+new,9,mtime=0); assert len(z)<=4<<20,'the initramfs for slot A is too large'; return z.ljust(4<<20,b'\0')
if MODE=='empty':
    # header and the four area descriptions, the same as on a factory disk; then only our own entries, no GOLD
    t=bytearray(8192); t[:8]=b'VERONA__'; struct.pack_into('<IIIII',t,0xc,1,0,0x400,0xc0,6*32)
    for i,(h,name) in enumerate((('01800000901900000000 0b00',b''),('02000000603300000000 0104',b'/system'),('02000000c07301000000 0104',b'/data'),('02000000802f00000000 0104',b'/cache'))):
        h=bytes.fromhex(h); t[0x20+i*48:0x20+i*48+len(h)]=h; t[0x30+i*48:0x30+i*48+len(name)]=name
    rfa=rd(P+'/initramfs-a.img')
    for i,(kind,addr,n,d) in enumerate(((2,AK,2,kern),(4,AD,5,dtb),(6,AR,3,rfa),(3,AD,6,dtb),(5,AR,4,rfs),(0x2b,AK,8,kern))): entry(t,0xe0+i*32,kind,addr,n,d)
    stock=bytes(8192); part={2:kern,3:rfa,5:dtb,4:rfs,6:dtb,8:kern}
else:
    stock=rd(W+'/p1.img')[:8192]; t=bytearray(stock); assert t[:8]==b'VERONA__' and u32(t,0x18)==0xc0 and u32(t,8)==checksum(t), 'unknown table'
    if MODE=='factory':
        assert u32(t,0x1c)==0x160, 'unknown table'; assert not any(t[0x240:0x400]), 'the place for the new entry is taken'
        assert t[0x1a0]==3 and u32(t,0x1aa)==SEC[6]*512 and t[0x1e0]==5 and u32(t,0x1ea)==SEC[4]*512
        entry(t,0x1a0,3,AD,6,dtb); entry(t,0x1e0,5,AR,4,rfs); entry(t,0x240,0x2b,AK,8,kern); struct.pack_into('<I',t,0x1c,0x180); nr=(2,3,5,7)
    elif MODE=='spare':
        at=places(t); assert set(at)-GOLD-{7}=={2,3,4,5,6,0x2b}, 'there is no Debian in slot B'
        def used(kind,n): off,ln,_,cs=struct.unpack_from('<IIII',t,at[kind]+10); d=rd(f'{W}/p{n}.img')[:ln]; assert off==SEC[n]*512 and len(d)==ln and sum(d)&0xffffffff==cs,f'partition {n} does not match the boot table'; return d
        kern,dtb,rfs=used(0x2b,8),used(3,6),used(5,4); rfa=for_slot_a(rfs)
        if 7 in at: # Android's audio firmware: slot B starts without one, so does the copy
            end=0xe0+u32(t,0x1c); t[at[7]:end]=t[at[7]+32:end]+bytes(32); struct.pack_into('<I',t,0x1c,u32(t,0x1c)-32); at=places(t)
        entry(t,at[2],2,AK,2,kern); entry(t,at[4],4,AD,5,dtb); entry(t,at[6],6,AR,3,rfa); nr=()
        for f,d in (('kernel-a',kern),('dtb-a',dtb),('initramfs-a',rfa)): open(f'{O}/{f}.img','wb').write(d)
    elif MODE=='rollback':
        s=rd(P+'/p1.img')[:8192]; assert s[:8]==b'VERONA__' and u32(s,0x18)==0xc0 and u32(s,8)==checksum(s), 'unknown saved table'
        at,old=places(t),places(s); assert set(at)-GOLD=={2,3,4,5,6,0x2b}, 'this table is not from a disk without Android'; assert {3,5,0x2b}<=set(old), 'there is no Debian in the saved slot B'
        def saved(kind,n): e=s[old[kind]:old[kind]+32]; assert u32(e,10)==SEC[n]*512; t[at[kind]:at[kind]+32]=e; return rd(f'{P}/p{n}.img')[:u32(e,14)]
        kern,dtb,rfs=saved(0x2b,8),saved(3,6),saved(5,4); nr=(2,3,5)
        assert b'no-android' in zlib.decompress(rfs,31), 'the saved initramfs is too old: it does not know disks without Android. Install a kernel package instead'
    else:
        at=places(t); assert set(at)-GOLD=={2,3,4,5,6,0x2b}, 'this table is not from a disk without Android'
        entry(t,at[3],3,AD,6,dtb); entry(t,at[5],5,AR,4,rfs); entry(t,at[0x2b],0x2b,AK,8,kern); nr=(2,3,5)
    part={n:rd(f'{W}/p{n}.img') for n in nr}; part.update({4:rfs,6:dtb,8:kern})
    if MODE=='spare': part.update({2:kern,3:rfa,5:dtb})
struct.pack_into('<I',t,8,checksum(t))
for n,d in part.items(): assert len(d)<=LIM[n],f'file for partition {n} is too large'
def start(slot):
    pl,fl=u32(t,0x18),u32(t,0x1c); assert u32(t,8)==checksum(t),'table checksum'
    kinds={'A':(2,4,6,7),'B':(3,5,0x2b,0x2c)}[slot]; mem=[]; got=set()
    for i in range(fl//32):
        o=0x20+pl+i*32; ty=t[o]; ver,addr,off,ln,pad,cs=struct.unpack_from('<IIIIII',t,o+2)
        if ty not in kinds or addr==0: continue
        n=[k for k,v in SEC.items() if v*512==off][0]; d=part[n][:ln]; assert len(d)==ln and sum(d)&0xffffffff==cs,(slot,ty,'checksum'); mem.append((addr,addr+ln,ty)); got.add(ty)
    mem.sort(); assert all(a[1]<=b[0] for a,b in zip(mem,mem[1:])),'overlap'; return got,[(hex(a),hex(b),ty) for a,b,ty in mem]
A,B=start('A'),start('B'); assert {2,4,6}<=A[0] and {3,5,0x2b}<=B[0]
img=zlib.decompress(kern,31); to,sz=struct.unpack_from('<QQ',img,8); assert img[56:60]==b'ARMd' and to==0x200000 and to+sz<0x1f00000 and len(img)<0x1400000
changed=[i for i in range(8192) if t[i]!=stock[i]]; print('slot A','(Android):' if MODE=='factory' else '(spare):  ',A[1]); print('slot B (Debian): ',B[1]); print('changed table bytes:',len(changed),*(('range',hex(min(changed)),hex(max(changed))) if changed else ()))
open(O+'/fw_table-b.bin','wb').write(bytes(t)); print('SIMULATION OK')
