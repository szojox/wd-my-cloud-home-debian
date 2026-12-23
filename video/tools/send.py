# send.py <file.nv12> <ip> <port> <frames> <frame bytes>: sends raw frames as fast as the network takes them, looping over the file
import socket,sys,time
f,ip,p,n,fs=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]),int(sys.argv[5])
d=open(f,'rb').read(); m=memoryview(d); k=len(d)//fs; s=socket.create_connection((ip,p)); s.setsockopt(socket.SOL_SOCKET,socket.SO_SNDBUF,4<<20); t=time.time()
for i in range(n): s.sendall(m[(i%k)*fs:(i%k+1)*fs])
s.shutdown(1); x=time.time()-t; print('PC sent %d frames in %.2f s = %.1f frames/s, %.0f Mbit/s'%(n,x,n/x,n*fs*8/x/1e6))
