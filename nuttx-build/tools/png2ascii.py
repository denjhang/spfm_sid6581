import sys, zlib, struct
def load(p):
    d=open(p,'rb').read()
    i=8; w=h=None; idat=b''
    while i<len(d):
        ln=struct.unpack('>I',d[i:i+4])[0]; typ=d[i+4:i+8]; body=d[i+8:i+8+ln]
        if typ==b'IHDR': w,h=struct.unpack('>II',body[:8])
        elif typ==b'IDAT': idat+=body
        i+=12+ln
    raw=zlib.decompress(idat)
    st=w*4+1
    rows=[raw[y*st+1:(y+1)*st] for y in range(h)]
    return w,h,rows
for p in sys.argv[1:]:
    w,h,rows=load(p)
    print('==',p,w,h)
    for y in range(0,h,4):
        line=''
        for x in range(0,w,2):
            r=rows[y][x*4]
            line+= '#' if r>128 else ('+' if r>40 else '.')
        print(line)
