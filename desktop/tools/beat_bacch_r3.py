"""Offline causal FIR refinement. No programme samples or detector output used."""
import numpy as np
from itertools import product
from scipy import fft
from scipy.optimize import minimize
from scipy.ndimage import gaussian_filter1d
# Standalone conventions from R1 fir_math and R2 causal. No file or dataset dependencies.
N=2048
F=fft.rfftfreq(N,1/48000)
I=np.eye(2)
def bands(n):
    def erb(h):return 21.4*np.log10(1+.00437*h)
    edges=(10**(np.linspace(erb(80),erb(16000),39)/21.4)-1)/.00437
    return np.unique(np.ceil(edges*n/48000).astype(int))
def diag(x):return x.diagonal(axis1=-2,axis2=-1)
def sig(x):
    a,b,c,d=x[...,0,0],x[...,0,1],x[...,1,0],x[...,1,1]
    h=(abs(a)**2+abs(b)**2+abs(c)**2+abs(d)**2)*.5
    return np.sqrt(h+np.sqrt(np.maximum(0,h*h-abs(a*d-b*c)**2)))
def minimum(logamp):
    c=fft.irfft(logamp,axis=0)
    c[1:N//2]*=2
    c[N//2+1:]=0
    return np.exp(fft.rfft(c,axis=0))

TRAIN=list(product([0,-2.4,2.4,-4.6,4.6],[0,-2.8,2.8,-5.7,5.7]))
K=10/np.log(10)
def cap(t):
    n=32768
    bound=sig(fft.rfft(t,n,axis=0)).max()+np.sum(sig(t)*np.arange(len(t))**2)*(.5*np.pi**2/n**2)
    u=min(1,.31999/max(bound-1,1e-10))
    y=t*u
    y[0]+=(1-u)*I
    return y.astype('f')
def probes(c,h0,mode):
    # Unit pressure probes across the stereo arc, plus quadrature.
    v=np.array([[1,r] for r in [0,.25,.5,.75,1,1j,-1j,-1]]+
               [[r,1] for r in [0,.25,.5,.75]],complex).T
    v/=np.linalg.norm(v,axis=0)
    ref=c@v
    orig=(c@h0)@v
    floor=.025*(abs(c)**2).sum(-1,keepdims=True)
    w=np.exp(-.5*((F-1350)/430)**2)[:,None,None]
    # Estimate the slowly varying envelope, then project to a minimum-phase multiplier.
    ratio=np.log((abs(orig)**2+floor)/(abs(ref)**2+floor))*.5
    target=ref*minimum(np.clip(gaussian_filter1d(ratio,16,axis=0),-.055,.055))
    weights=(w+.11+.55*np.exp(-.5*((F[:,None,None]-4500)/960)**2))/(abs(ref)**2+floor+1e-12)
    edges=(10**(np.arange(50)/21.4)-1)/.00437
    ix=np.unique(np.searchsorted(F,edges[(edges>=300)&(edges<12000)]))
    centers=.5*(F[ix[1:]]+F[ix[:-1]])
    sl=slice(ix[0],ix[-1])
    def group(x):return np.add.reduceat(x,ix[:-1]-ix[0],axis=0)
    refp=group(abs(ref[sl])**2)+1e-14
    rep=np.repeat(np.arange(len(ix)-1),np.diff(ix))
    local=np.exp(-.5*((centers-1350)/350)**2)[:,None,None]
    def loss(h):
        y=c@h@v
        if mode=='B':
            err=y-target
            value=np.mean(weights*abs(err)**2)
            dy=weights*err/err.size
        else:
            p=group(abs(y[sl])**2)+1e-14
            r=K*np.log(p/refp)
            # Upper envelope of the second valley whenever a target dip is paired.
            l=r[:-2]; m=r[1:-1]; u=r[2:]
            depth=np.maximum(0,np.minimum(l,u)-m-.25)
            paired=np.maximum(0,depth.sum(0)-depth)
            active=local[1:-1]*(paired>0)
            value=(active*depth**2).mean()
            a=active*depth/depth.size
            dr=np.zeros_like(r)
            dr[1:-1]-=a;dr[:-2]+=a*(l<=u);dr[2:]+=a*(l>u)
            d=np.diff(r,axis=0)
            wt=.08+.8*local[1:]
            value+=np.mean(wt*d*d)
            dr[1:]+=wt*d/d.size;dr[:-1]-=wt*d/d.size
            dy=np.zeros_like(y)
            dy[sl]=(2*K*dr/p)[rep]*y[sl]
        return value,c.conj().transpose(0,2,1)@dy@v.conj().T
    return loss
def design(g, t0, angle, rt60):
    """Return float32 [192,2,2] for Bank::certifyR3 at 48 kHz.

    g is the complex frequency response [25 poses in TRAIN order,1025 bins,
    ear,speaker] on a 2048-point FFT. t0 is the causal R2 seed without delay.
    angle is the positive speaker half-angle in degrees, rt60 in seconds.
    """
    g = np.asarray(g, dtype=np.complex128)
    t0 = np.asarray(t0, dtype=np.float64)
    if (g.shape != (25,1025,2,2) or t0.shape != (192,2,2)
            or not np.isfinite(g).all() or not np.isfinite(t0).all()
            or not 0 < angle <= 90 or not 0 <= rt60 < np.inf):
        raise ValueError("invalid calibration")
    if angle <= 15 and 0 < rt60 <= .35:
        weight, goal, low, trust = .96, 11, 1150, 5
    elif angle >= 25:
        weight, goal, low, trust = (1.25,13.5,25,5) if rt60 else (.85,12.8,0,4)
    else:
        weight, goal, low, trust = .67,11.7,0,4
    h0=fft.rfft(t0,N,axis=0)
    paired = probes(g[0], h0, 'C')
    pressure = probes(g[0], h0, 'B')
    def extra(h):
        a, da = paired(h)
        b, db = pressure(h)
        return a + 18*b, da + 18*db
    ix=bands(N)
    sl=slice(ix[0],ix[-1])
    c=g[:,sl]
    d=diag(c)
    def group(x):return np.add.reduceat(x,ix[:-1]-ix[0],axis=1)
    rep=np.repeat(np.arange(len(ix)-1),np.diff(ix))
    ref=group(abs(d)**2)
    rw=group(abs(diag(c[:,:,::-1,:]))**2)
    w=1.+.2*(F[ix[:-1]]>4000)[:,None]
    lf=(low/(1+(F/530)**8))[:,None,None]/len(F)
    wt=(trust+200*np.exp(-.5*((F-4200)/750)**2))[:,None,None]/len(F)
    def objective(x):
        h=fft.rfft(x.reshape(t0.shape),N,axis=0)
        y=c@h[sl]
        p=diag(y);q=diag(y[:,:,::-1,:])
        a=group(abs(p)**2)+1e-16
        b=group(abs(q)**2)+1e-16
        tone=K*np.log(a/ref)
        value=np.mean(w*K*np.log(b/rw)+goal*tone**2-.6*tone)
        dp=(K*(2*goal*tone-.6)/a)[:,rep]*p
        dq=(w*K/b)[:,rep]*q
        dy=np.stack([np.stack([dp[:,:,0],dq[:,:,1]],-1),np.stack([dq[:,:,0],dp[:,:,1]],-1)],-2)
        val,dh=extra(h)
        value+=weight*val+np.sum(wt*abs(h-h0)**2)
        dh=weight*dh+wt*(h-h0)
        dh[sl]+=np.einsum('pfij,pfik->fjk',c.conj(),dy)/a.size
        value+=np.sum(lf*abs(h-I)**2)
        dh+=lf*(h-I)
        over=sig(h)>1.308
        if over.any():
            u,s,v=np.linalg.svd(h[over])
            ex=s[:,0]-1.308
            value+=np.sum(ex**2)
            dh[over]+=ex[:,None,None]*u[:,:,:1]*v[:,:1,:]
        dh[[0,-1]]*=2
        return value,(fft.irfft(dh,axis=0)[:len(t0)]*N).ravel()
    opt=minimize(objective,t0.ravel(),jac=True,method='L-BFGS-B',options={'maxiter':55})
    return cap(opt.x.reshape(t0.shape))
