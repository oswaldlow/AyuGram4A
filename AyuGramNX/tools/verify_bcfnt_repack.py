#!/usr/bin/env python3
"""Prove repacked mkbcfnt A4 files preserve every glyph pixel and advance."""
import argparse
import hashlib
import json
import struct
from pathlib import Path

class Font:
    def __init__(self, path):
        self.data = path.read_bytes()
        assert self.data[:4] == b'CFNT'
        t = self.data.index(b'TGLP')
        (self.cw,self.ch,self.baseline,self.maxw,self.sheet_size,self.sheets,self.fmt,
         self.cols,self.rows,self.sw,self.sh,self.offset) = struct.unpack_from('<BBBBIHHHHHHI', self.data,t+8)
        assert self.fmt == 11 and self.sw == self.sh == 1024
        c = self.data.index(b'CWDH',self.offset+self.sheet_size*self.sheets)
        start,end = struct.unpack_from('<HH',self.data,c+8)
        assert start == 0
        self.count = end
        self.metrics = self.data[c+16:c+16+3*self.count]
        self.codes = {}
        p=struct.unpack_from('<I', self.data,self.data.index(b'FINF')+24)[0]-8
        while p>=0:
            _,a,b,method,_,nextp=struct.unpack_from('<IHHHHI',self.data,p+4)
            pos=p+20
            if method==0:
                first=struct.unpack_from('<H',self.data,pos)[0]
                self.codes.update({cp:first+cp-a for cp in range(a,b+1)})
            elif method==1:
                for cp in range(a,b+1):
                    i=struct.unpack_from('<H',self.data,pos+2*(cp-a))[0]
                    if i!=0xffff:self.codes[cp]=i
            elif method==2:
                n=struct.unpack_from('<H',self.data,pos)[0]
                for i in range(n):
                    cp,index=struct.unpack_from('<HH',self.data,pos+2+i*4);self.codes[cp]=index
            else:raise AssertionError('Unknown CMAP method')
            if not nextp:break
            p=nextp-8
        self.morton=[sum(((x>>b)&1)<<(2*b) for b in range(3)) for x in range(8)]
    def pixel(self,sheet,x,y):
        pixel=((y//8)*(self.sw//8)+x//8)*64+self.morton[x%8]+2*self.morton[y%8]
        value=self.data[self.offset+sheet*self.sheet_size+pixel//2]
        return (value >> (4*(pixel%2))) & 15
    def glyph(self,index,width):
        sheet,local=divmod(index,self.cols*self.rows)
        x=(local%self.cols)*(self.cw+1)+1;y=(local//self.cols)*(self.ch+1)+1
        return bytes(self.pixel(sheet,x+dx,y+dy) for dy in range(self.ch) for dx in range(width))

def verify(original, repacked):
    a,b=Font(original),Font(repacked)
    assert a.count==b.count and a.metrics==b.metrics and a.codes==b.codes
    assert a.ch==b.ch and a.baseline==b.baseline
    digest=hashlib.sha256()
    for i in range(a.count):
        width=a.metrics[i*3+1]
        assert width<=min(a.cw,b.cw)
        before,after=a.glyph(i,width),b.glyph(i,width)
        assert before==after, f'Glyph pixels changed: {i}'
        digest.update(before)
    return {'original_bytes':len(a.data),'repacked_bytes':len(b.data),'glyphs':a.count,
            'pixels_metrics_and_codepoints_equal':True,'glyph_pixels_sha256':digest.hexdigest()}

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('original',type=Path);parser.add_argument('repacked',type=Path)
    args=parser.parse_args();print(json.dumps(verify(args.original,args.repacked),indent=2))
