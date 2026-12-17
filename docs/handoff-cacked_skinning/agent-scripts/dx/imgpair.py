"""imgpair.py A B [A B ...] : imgdiff.py's two figures for pairs of png files (any names), and the bounding box of the pixels over 8."""
import sys, zlib, struct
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
a = sys.argv[1:]
for i in range(0, len(a) - 1, 2):
    w,h,bp,A=png(a[i]); _,_,bq,B=png(a[i+1]); t=c=0; x0=y0=10**9; x1=y1=-1; big=0
    for p in range(w*h):
        m=max(abs(A[p*bp+j]-B[p*bq+j]) for j in range(3)); t+=m
        if m>8:
            c+=1; x=p%w; y=p//w
            x0=min(x0,x); x1=max(x1,x); y0=min(y0,y); y1=max(y1,y)
        if m>big: big=m
    print("%-28s %-28s mean %.3f  over 8: %.2f %%  largest %d  box x %s..%s y %s..%s" % (a[i][-28:], a[i+1][-28:], t/(w*h), 100.0*c/(w*h), big, x0 if c else "-", x1 if c else "-", y0 if c else "-", y1 if c else "-"))
