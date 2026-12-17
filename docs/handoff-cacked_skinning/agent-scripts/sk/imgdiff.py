"""imgdiff.py A B : mean absolute difference and share of changed pixels of same-named png files in two folders."""
import sys,os,zlib,struct
def png(p):
    d=open(p,"rb").read(); i=8; z=b""
    while i<len(d):
        n,t=struct.unpack(">I4s",d[i:i+8]); c=d[i+8:i+8+n]; i+=12+n
        if t==b"IHDR": w,h,bd,ct=struct.unpack(">IIBB",c[:10])
        if t==b"IDAT": z+=c
    r=zlib.decompress(z); bpp={2:3,6:4,0:1}[ct]; st=w*bpp; out=bytearray(); prev=bytearray(st); k=0
    for y in range(h):
        f=r[k]; l=bytearray(r[k+1:k+1+st]); k+=1+st
        if f==1:
            for x in range(bpp,st): l[x]=(l[x]+l[x-bpp])&255
        elif f==2:
            for x in range(st): l[x]=(l[x]+prev[x])&255
        elif f==3:
            for x in range(st): l[x]=(l[x]+(((l[x-bpp] if x>=bpp else 0)+prev[x])>>1))&255
        elif f==4:
            for x in range(st):
                a=l[x-bpp] if x>=bpp else 0; b=prev[x]; c=prev[x-bpp] if x>=bpp else 0; q=a+b-c; pa,pb,pc=abs(q-a),abs(q-b),abs(q-c)
                l[x]=(l[x]+(a if pa<=pb and pa<=pc else b if pb<=pc else c))&255
        out+=l; prev=l
    return w,h,bpp,out
A,B=sys.argv[1:3]
for n in sorted(os.listdir(A)):
    if not os.path.exists(os.path.join(B,n)): continue
    w,h,bp,a=png(os.path.join(A,n)); _,_,bq,b=png(os.path.join(B,n)); t=c=0
    step=3
    for p in range(0,w*h,step):
        m=max(abs(a[p*bp+j]-b[p*bq+j]) for j in range(3)); t+=m; c+=m>8
    print("%-12s mean %.3f  over 8: %.2f %%"%(n,t/(w*h/step),100*c/(w*h/step)))
