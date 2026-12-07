import struct,sys
def kern(n): k=bytearray(n); k[0x38:0x3c]=b'ARM\x64'; k[0]=0xAA; k[-1]=0xBB; return bytes(k)
def up(n,a=4096): return (n+a-1)//a*a
def v2(path):
    k,r,d=kern(0x123456),b'R'*0x45678,b'D'*0x2345
    h=bytearray(2048); h[:8]=b'ANDROID!'
    struct.pack_into('<IIIIIIII',h,8,len(k),0x80080000,len(r),0x84080000,0,0,0x88000000,4096)
    struct.pack_into('<I',h,40,2); struct.pack_into('<I',h,1632,0); struct.pack_into('<I',h,1648,len(d)); struct.pack_into('<Q',h,1652,0x8a000000)
    out=bytes(h).ljust(4096,b'\0')+k.ljust(up(len(k)),b'\0')+r.ljust(up(len(r)),b'\0')+d.ljust(up(len(d)),b'\0')+b'SEANDROIDENFORCE'
    open(path,'wb').write(out)
def v4(path):
    k,r=kern(0x200000-0x1000),b'R'*0x10000
    h=bytearray(4096); h[:8]=b'ANDROID!'; struct.pack_into('<II',h,8,len(k),len(r)); struct.pack_into('<I',h,40,4); struct.pack_into('<I',h,1580,0)
    open(path,'wb').write(bytes(h)+k.ljust(up(len(k)),b'\0')+r.ljust(up(len(r)),b'\0'))
v2('test/fake_v2.img'); v4('test/fake_v4.img')
