"""Windows x64, Python + NumPy. No audio device, no network."""
import os,sys,subprocess as sp,json,wave
from pathlib import Path
import numpy as np
import struct
root=Path.cwd()/'hybrid-check'
root.mkdir(exist_ok=True)
guard=Path(sys.argv[2]) if len(sys.argv)>2 and sys.argv[2] else None
fs=N=48000
F=131072
hz=np.fft.rfftfreq(F,1/fs)
def fft(x): return np.fft.rfft(x,F)
def db(x): return 20*np.log10(np.maximum(abs(x),1e-12))
def rms(x): return np.sqrt(np.mean(x*x))
def peak(f,g,q):
    z=np.exp(-2j*np.pi*np.arange(N//2+1)/N)
    w=2*np.pi*f/fs
    s=np.sin(w)/(2*q)
    a=10**(g/40)
    return (1+s*a-2*np.cos(w)*z+(1-s*a)*z*z)/(1+s/a-2*np.cos(w)*z+(1-s/a)*z*z)
def room(x,ear):
    # Axial pressure eigenfunction, sparse specular and diffuse paths.
    rng=np.random.default_rng(772)
    out=np.zeros((4,N))
    L=3.6
    for c,(d,pos) in enumerate(zip([380,380,380,332],[.5,.65,.24,2.65])):
        d+=round((x-1.1)*[34,-34,24,-24][c])
        out[c,d]=1
        out[c,d+365+13*c]=.13
        out[c,d+751]=-.07
        t=np.arange(N-1800)/fs
        out[c,1800:]=rng.normal(size=t.size)*.0013*np.exp(-24*t)
        if c<2:
            h=peak(3200,3.5,1.2)*peak(800,-2.5,1.2)
            if ear: h*=peak(7300+ear*400,-17,3)
            out[c]=np.fft.irfft(np.fft.rfft(out[c])*h)
        t=np.arange(N-500)/fs
        for mode,rt,amp in [(1,.86,.0045),(2,.21,.0012)]:
            out[c,500:]+=amp*np.cos(mode*np.pi*x/L)*np.cos(mode*np.pi*pos/L)*np.exp(-6.908*t/rt)*np.cos(2*np.pi*mode*343/(2*L)*t)
    return out
edges=(10**(np.linspace(21.4*np.log10(1+.00437*201),21.4*np.log10(1+.00437*15000),41)/21.4)-1)/.00437
def erb(h):
    ix=np.searchsorted(hz,edges)
    return np.stack([db(np.sqrt(np.mean(abs(h[...,a:b])**2,axis=-1))) for a,b in zip(ix,ix[1:])],-1)
def measurements():
    omni=room(1.1,0)
    train=np.array([room(x+.085*e,e) for x in [1.1,.8,1.4] for e in [-1,1]])
    paths=np.vstack((train.reshape(24,N),omni)).astype('<f4')
    paths.tofile('measure.bin')
    data=paths.T.tobytes()
    Path('input.wav').write_bytes(struct.pack('<4sI8sIHHIIHH4sI',b'RIFF',36+len(data),b'WAVEfmt ',16,3,28,fs,fs*112,112,32,b'data',len(data))+data)
    ears=erb(fft(train[:,:2,:700]))
    return omni,ears,train
def decay(ir):
    e=np.cumsum(ir[::-1]**2)[::-1]
    start=round(.045*fs)
    curve=db(np.sqrt(e/e[start]))
    def fit(stop):
        i=np.flatnonzero((curve<=-5)&(curve>=-stop))
        assert len(i)>100
        return -60000/np.polyfit(i/fs,curve[i],1)[0]
    return fit(25),fit(35)
def evaluate(omni,ears,train):
    filters=np.fromfile('filters.bin','<f4').reshape(4,2,N,4).transpose(0,1,3,2)
    assert np.isfinite(filters).all()
    G=fft(filters)
    direct=fft(omni[:2,:700])
    bands=erb(direct)
    naive=np.clip(-ears.mean(0),-18,6)
    print('naive',rms(bands+naive),naive.max())
    stats={'naive':dict(erb=rms(bands+naive),boost=naive.max()),'uncorrected':dict(erb=rms(bands))}
    rx=np.array([room(x+.085*e,e) for x in [.94,1.26] for e in [-1,1]])
    for label,R in [('fit',train),('hold',rx)]:
        H=fft(R)
        for j,name in enumerate(['public','bass','active','supportOff']):
            Y=np.einsum('eof,iof->eif',H,G[j])
            ir=np.fft.irfft(Y)
            low=db(Y[..., (hz>=20)&(hz<200)])
            z=np.exp(-2j*np.pi*hz/fs)
            k=np.tan(np.pi*200/fs)
            lp=(k*k*(1+z)**2/((1-z)**2+np.sqrt(2)*k*(1-z*z)+k*k*(1+z)**2))**2
            low_ir=np.fft.irfft(Y*lp)
            times=np.array([decay(y) for y in low_ir.reshape(-1,F)])
            pred=erb(direct*G[j,np.arange(2),np.arange(2)])
            pre=max(db(np.linalg.norm(y[:np.argmax(abs(y))])/np.linalg.norm(y)) for y in ir.reshape(-1,F))
            shape=rms(pred-pred.mean(-1,keepdims=True))
            notch=(edges[:-1]>6000)&(edges[:-1]<8500)
            row=dict(shape=shape,notch=pred[:,notch].max(),peak=low.max(),dip=rms(np.minimum(0,low)),T20=times[:,0].mean(),T30=times[:,1].mean(),erb=rms(pred),pre=pre)
            print(label,name,{k:round(float(v),4) for k,v in row.items()})
            stats[label+name]=row
            if label=='fit' and j in (0,2):
                rng=np.random.default_rng(384)
                x=rng.normal(size=(2,3*fs))*.035
                x*=np.minimum(1,np.minimum(np.arange(x.shape[1]),np.arange(x.shape[1])[::-1])/3000)
                y=np.fft.irfft(np.einsum('eif,if->ef',np.fft.rfft(ir[:2],524288),np.fft.rfft(x,524288))).T[:4*fs]
                print('level',name,db(rms(y)))
                y*=.04/rms(y)
                assert abs(y).max()<1
                with wave.open(name+'.wav','wb') as w:
                    w.setparams((2,2,fs,0,'NONE','NONE'));w.writeframes(np.round(y*32767).astype('<i2').tobytes())
    return stats
def run():
    if not __debug__: raise RuntimeError("Assertions required")
    os.chdir(root)
    data=measurements()
    r=sp.run([sys.argv[1]],cwd=Path.cwd(),capture_output=True,text=True,creationflags=sp.CREATE_NO_WINDOW)
    print(r.stdout);r.check_returncode()
    rt=[]
    for line in r.stdout.splitlines():
        if line.startswith(('public','active')):
            name,n,p,q=line.split()
            rt.append(dict(name=name,new=int(n),p99_us=float(p),p999_us=float(q),budget_us=128e6/fs))
    Path('rt.json').write_text(json.dumps(rt))
    stats=evaluate(*data)
    codes=[]
    for profile in (['general','spatial'] if guard else []):
        codes.append(sp.call([sys.executable,'-B',guard,'--candidate','active.wav','--reference','public.wav','--profile',profile,'--json',root/(profile+'.json'),'--rt-log','rt.json','--no-html'],cwd=Path.cwd()))
    (root/'metrics.json').write_text(json.dumps(dict(stats=stats,rt=rt,log=r.stdout),indent=2,allow_nan=False))
    assert codes==([0,0] if guard else []) and len(rt)==2 and all(x['new']==0 and x['p999_us']<x['budget_us'] for x in rt)
    for label in ['fit','hold']:
        a,b=stats[label+'active'],stats[label+'public']
        assert a['T30']<stats[label+'supportOff']['T30'] and a['shape']<b['shape']
        assert a['notch']<1 and a['erb']<stats['naive']['erb']
        assert a['peak']<3 and max(a['T20'],a['T30'])<350 and a['erb']<.65
        assert a['pre']<=-40 and all(a[k]<b[k] for k in ['peak','dip','T20','T30','erb'])
if __name__=='__main__':
    run()
    print('PASS')
