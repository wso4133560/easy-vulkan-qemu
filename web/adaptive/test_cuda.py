#!/usr/bin/env python3
"""Generate independent deterministic low-delay reference streams, no desktop files."""
import json,struct,subprocess,time,re,statistics,sys
from pathlib import Path
def pattern(w,h,n):
 src=f'testsrc2=size={w}x{h}:rate=60'
 b=subprocess.check_output(['ffmpeg','-nostdin','-v','error','-f','lavfi','-i',src,'-frames:v',str(n),'-pix_fmt','yuv420p','-c:v','libx264','-qp','18','-bf','0','-preset','veryfast','-x264-params','slices=1:aud=1:scenecut=0:keyint=120:repeat-headers=1','-threads','2','-f','h264','-'])
 p=[m.start()for m in re.finditer(b'\x00\x00\x00\x01\x09',b)]+[len(b)]
 assert len(p)==n+1
 return [b[a:c]for a,c in zip(p,p[1:])]
def check(out,w,h):
 y=subprocess.run(['ffmpeg','-nostdin','-v','error','-xerror','-threads','2','-f','h264','-i','pipe:','-an','-vf','scale=32:24','-pix_fmt','gray','-f','rawvideo','-'],input=b''.join(out),stdout=subprocess.PIPE,check=True).stdout
 assert len(y)==len(out)*768,(len(y),len(out))
 assert len(set(y[i:i+768] for i in range(0,len(y),768)))>=len(out)*.8
def cmd(p,op,n,w=0,h=0,b=b''):
 p.stdin.write(struct.pack('!4I',op,n,w,h)+b);p.stdin.flush()
 t=p.stdout.read(12)
 assert len(t)==12,('relay ended',p.poll())
 typ,size,key=struct.unpack('!3I',t)
 assert typ==(2 if op==2 else 1) and (op==2 or size==0)
 return p.stdout.read(size),key
def main():
 t0=time.monotonic();rows=[]
 p=subprocess.Popen(['./cuda-relay'],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
 try:
  for w,h,n in [(1024,768,480),(640,360,90),(1024,768,100)]:
   b=pattern(w,h,n);out=[];k=[];ts=[];step=2
   for i,src in enumerate(b):
    t=time.monotonic();cmd(p,3 if i==0 else 1,len(src),w,h,src)
    if i%step!=step-1:continue
    rate=[1100000,300000,1000000,450000][i//120]
    force=int(n==100 and i==51)
    y,isKey=cmd(p,2,rate,force)
    assert y and (i!=1 or isKey)
    assert sum((y[m.end()]&31)in (1,5) for m in re.finditer(b'\x00\x00\x01',y))==1
    if isKey:k.append(i)
    out.append(y);ts.append(round((time.monotonic()-t)*1e3,3))
   assert k==([1,51]if n==100 else[1]),k
   check(out,w,h)
   if n==100:check(out[25:],w,h)
   q=dict(w=w,h=h,decoded=n,encoded=len(out),keys=k,bytes=[len(v)for v in out],fps30kbps=[round(sum(len(y)for y in out[j:j+60])*8*30/len(out[j:j+60])/1000)for j in range(0,len(out),60)],median_ms=statistics.median(ts),first_ms=ts[0])
   print(w,h,n,len(out),k,q['fps30kbps'],q['median_ms'],flush=True)
   rows.append(q)
  p.stdin.close();assert p.wait(timeout=8)==0
 finally:
  if p.poll()==None:p.terminate();p.wait(timeout=5)
 print('seconds',round(time.monotonic()-t0,3))
 if len(sys.argv)>1:
  with open(sys.argv[1],'x')as f:json.dump(rows,f)
if __name__=='__main__':main()
