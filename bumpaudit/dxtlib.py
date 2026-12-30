import struct,numpy as np
def dec(b,w,h,f):
    bs=8 if f==0x31545844 else 16; bw,bh=(w+3)//4,(h+3)//4
    a=np.frombuffer(b,np.uint8)[:bw*bh*bs].reshape(-1,bs); c=a[:,-8:]; c0=c[:,0].astype(int)|c[:,1].astype(int)<<8; c1=c[:,2].astype(int)|c[:,3].astype(int)<<8
    e=lambda v:np.stack([(v>>11&31)*255/31,(v>>5&63)*255/63,(v&31)*255/31],-1); p0,p1=e(c0),e(c1); P=np.stack([p0,p1,(2*p0+p1)/3,(p0+2*p1)/3],1)
    if bs==8: m=c0<=c1; P[m,2]=(p0[m]+p1[m])/2; P[m,3]=0
    ix=np.stack([(c[:,4+i//4]>>(2*(i%4)))&3 for i in range(16)],1); px=P[np.arange(len(P))[:,None],ix]
    al=np.full((len(P),16),255.) if bs==8 else np.stack([(a[:,i//2]>>(4*(i%2)))&15 for i in range(16)],1)*17.
    return np.concatenate([px,al[...,None]],-1).reshape(bh,bw,4,4,4).transpose(0,2,1,3,4).reshape(bh*4,bw*4,4)[:h,:w]
def dds(p):
    b=open(p,'rb').read(); h,w=struct.unpack_from('<II',b,12); f=struct.unpack_from('<I',b,84)[0]
    if f: return dec(b[128:],w,h,f)
    return np.frombuffer(b[128:],np.uint8).reshape(h,w,4)[...,[2,1,0,3]].astype(float)
