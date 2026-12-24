"""Where the numbers in shaders/atmosphere.slang and tests/render/sky_test.cpp come from. Run by hand, about 40 s. An argument is the visual range
in km, instead of 54.

A sky with single and approximate multiple scattering (Hillaire 2020), computed at 18 wavelengths and integrated to linear
Rec. 709, and the same with the three coefficients per effect that the shader uses: those at 680, 550 and 440 nm, as published
(Hillaire 2020, table 1) and as Unreal documents them. They make a low sun redder than the spectrum does, on purpose. The air
is that of the shader; the code is independent of it. Spectra: ASTM E490 sunlight and Serdyuchenko ozone as published with Bruneton 2017, 360 to 830 nm by
10; CIE 1931 observer by the fits of Wyman 2013. IES: the clear-sky illuminance model of Gillette and Treado.
What the haze scatters nearly straight on counts as not scattered, but not for the peak of its pattern around the sun, as in
the shader; sky_photons.py checks that.
"""
import math, sys
SUN=[1.11776,1.14259,1.01249,1.14716,1.72765,1.73054,1.6887,1.61253,1.91198,2.03474,2.02042,2.02212,1.93377,1.95809,1.91686,1.8298,1.8685,1.8931,1.85149,1.8504,1.8341,1.8345,1.8147,1.78158,1.7533,1.6965,1.68194,1.64654,1.6048,1.52143,1.55622,1.5113,1.474,1.4482,1.41018,1.36775,1.34188,1.31429,1.28303,1.26758,1.2367,1.2082,1.18737,1.14683,1.12362,1.1058,1.07124,1.04992]
O3=[1.18e-27,2.182e-28,2.818e-28,6.636e-28,1.527e-27,2.763e-27,5.52e-27,8.451e-27,1.582e-26,2.316e-26,3.669e-26,4.924e-26,7.752e-26,9.016e-26,1.48e-25,1.602e-25,2.139e-25,2.755e-25,3.091e-25,3.5e-25,4.266e-25,4.672e-25,4.398e-25,4.701e-25,5.019e-25,4.305e-25,3.74e-25,3.215e-25,2.662e-25,2.238e-25,1.852e-25,1.473e-25,1.209e-25,9.423e-26,7.455e-26,6.566e-26,5.105e-26,4.15e-26,4.228e-26,3.237e-26,2.451e-26,2.801e-26,2.534e-26,1.624e-26,1.465e-26,2.078e-26,1.383e-26,7.105e-27]
lam=[360+10*i for i in range(48)]
g=lambda x,m,a,b: math.exp(-0.5*((x-m)*(a if x<m else b))**2)
X=lambda l:0.362*g(l,442.0,.0624,.0374)+1.056*g(l,599.8,.0264,.0323)-0.065*g(l,501.1,.0490,.0382)
Y=lambda l:0.821*g(l,568.8,.0213,.0247)+0.286*g(l,530.9,.0613,.0322)
Zf=lambda l:1.217*g(l,437.0,.0845,.0278)+0.681*g(l,459.0,.0385,.0725)
def rgb(spec):
    x=y=z=0
    for l,s in zip(lam,spec): x+=X(l)*s;y+=Y(l)*s;z+=Zf(l)*s
    k=683*10; x*=k;y*=k;z*=k
    return (3.2406*x-1.5372*y-.4986*z,-.9689*x+1.8758*y+.0415*z,.0557*x-.2040*y+1.0570*z)
beta_r=[1.24062e-6*(l*1e-3)**-4*1e3 for l in lam]   # per km
beta_o=[c*300*2.687e20/15000*1e3 for c in O3]
if __name__=='__main__': print('check at 680,550,440: rayleigh',[round(beta_r[lam.index(l)]*1e3,3) for l in (680,550,440)],'ozone',[round(beta_o[lam.index(l)]*1e3,3) for l in (680,550,440)],'solar lux',round(683*10*sum(Y(l)*s for l,s in zip(lam,SUN))))
s0=rgb(SUN)
if __name__=='__main__': print('effective thin coefficients in sRGB, relative to the sun: rayleigh',[round(1e3*a/b,3) for a,b in zip(rgb([b*s for b,s in zip(beta_r,SUN)]),s0)],'ozone',[round(1e3*a/b,3) for a,b in zip(rgb([b*s for b,s in zip(beta_o,SUN)]),s0)])

G,T=6360.,6460.
def run(channels, el, aod, ang=1.3, ssa=.92, gm=.76, alb=.3, views=((90,0),(45,0),(45,90),(45,180),(10,90),(2,90))):
    """channels: list of (rayleigh, ozone, aerosol extinction) per km at the ground. Returns per channel: sun, sky E, radiances for 1 unit of sun above the air."""
    out=[]
    for number,(br,bo,bm) in enumerate(channels):
        ground=alb[number] if isinstance(alb,tuple) else alb
        fwd=gm*gm; beam=bm*(1-ssa*fwd)
        def ext(h,haze=beam): return br*math.exp(-h/8)+bo*max(0,1-abs(h-25)/15)+haze*math.exp(-h/1.2)
        N=40
        def trans(r,mu,haze=beam):
            if mu<0 and r*r*(mu*mu-1)+G*G>=0: return 0.
            end=-r*mu+math.sqrt(r*r*(mu*mu-1)+T*T); d=0;b=0
            for i in range(N):
                n=end*((i+1)/N)**2; t=(b+n)/2; d+=ext(math.sqrt(r*r+t*t+2*r*mu*t)-G,haze)*(n-b); b=n
            return math.exp(-d)
        hs=[0.01+ (100-.02)*(i/11)**2.5 for i in range(12)]; mus=[-.2+1.2*i/15 for i in range(16)]
        tab=[[trans(G+h,m) for m in mus] for h in hs]
        tabw=[[trans(G+h,m,bm) for m in mus] for h in hs]; gw=gm/(1+gm)
        def look(tb,h,m):
            a=min(max(((max(h,.01)-.01)/99.98)**(1/2.5)*11,0),10.999); b=min(max((m+.2)/1.2*15,0),14.999); i,j=int(a),int(b);u,v=a-i,b-j
            return (tb[i][j]*(1-v)+tb[i][j+1]*v)*(1-u)+(tb[i+1][j]*(1-v)+tb[i+1][j+1]*v)*u
        def march(r,d,s,steps,iso,ms=None):
            mu=d[1]; disc=r*r*(mu*mu-1)+G*G; gr=mu<0 and disc>=0
            end=(-r*mu-math.sqrt(disc)) if gr else -r*mu+math.sqrt(r*r*(mu*mu-1)+T*T)
            c=sum(a*b for a,b in zip(d,s)); pr=1/(4*math.pi) if iso else 3/(16*math.pi)*(1+c*c)
            pm=(1-fwd)/(4*math.pi) if iso else 3/(8*math.pi)*(1-gm*gm)*(1+c*c)/((2+gm*gm)*(1+gm*gm-2*gm*c)**1.5)
            peak=0 if iso else max(pm-(1-fwd)*(1-gw*gw)/(4*math.pi*(1+gw*gw-2*gw*c)**1.5),0); pm-=peak
            L=F=0;tr=trw=1;b=0
            for i in range(steps):
                n=end*((i+1)/steps)**2;dt=n-b;t=(b+n)/2;b=n
                p=(d[0]*t,r+d[1]*t,d[2]*t);R=math.sqrt(sum(q*q for q in p));h=R-G;m=sum(a*q for a,q in zip(p,s))/R
                sr=br*math.exp(-h/8);sm=bm*ssa*math.exp(-max(h,0)/1.2);e=ext(h);q=look(tab,h,m)*(sr*pr+sm*pm)
                if ms: q+=(sr+sm*(1-fwd))*look(ms,h,m)
                k=math.exp(-e*dt);ga=(1-k)/max(e,1e-12);L+=tr*q*ga;F+=tr*(sr+sm*(1-fwd))*ga;tr*=k
                if peak: w=ext(h,bm);k=math.exp(-w*dt);L+=trw*look(tabw,h,m)*sm*peak*(1-k)/max(w,1e-12);trw*=k
            if gr:
                p=(d[0]*end,r+d[1]*end,d[2]*end);R=math.sqrt(sum(q*q for q in p));m=sum(a*q for a,q in zip(p,s))/R
                L+=tr*ground/math.pi*max(m,0)*look(tab,.01,m)+(tr*ground*look(ms,.01,m) if ms else 0)
            return L,F
        ms=[]
        for h in hs:
            row=[]
            for m in mus:
                s=(math.sqrt(max(0,1-m*m)),m,0);L=F=0
                for i in range(6):
                    z=1-2*(i+.5)/6;q=math.sqrt(1-z*z)
                    for j in range(6):
                        ph=2*math.pi*(j+.5)/6;a,f=march(G+h,(q*math.cos(ph),z,q*math.sin(ph)),s,16,True);L+=a/36;F+=f/36
                row.append(L/(1-F))
            ms.append(row)
        e=math.radians(el);s=(math.cos(e),math.sin(e),0)
        E=0;A=16;P=16
        for i in range(A):
            th=(i+.5)/A*math.pi/2
            for j in range(P):
                ph=math.pi*(j+.5)/P;d=(math.cos(th)*math.cos(ph),math.sin(th),math.cos(th)*math.sin(ph))
                E+=march(G+.002,d,s,24,False,ms)[0]*math.sin(th)*math.cos(th)*(math.pi/2/A)*(2*math.pi/P)
        vs=[]
        for v,az in views:
            a,b=math.radians(v),math.radians(az);vs.append(march(G+.002,(math.cos(a)*math.cos(b),math.sin(a),math.cos(a)*math.sin(b)),s,24,False,ms)[0])
        out.append((trans(G+.01,math.sin(e),bm),E,vs))
    return out
lum=lambda c:.2126*c[0]+.7152*c[1]+.0722*c[2]
def show(name,sun,E,views,el):
    # per lux of normal sunlight at the ground, each channel relative to the sun (white balance on the sun)
    s=math.sin(math.radians(el)); r=[a/(b*s) for a,b in zip(E,sun)]
    # luminance ratio uses channel values themselves
    print(f"{name:26s} el {el}: sky/sun horizontal lum {lum(E)/(lum(sun)*s):.3f}  rgb {[round(x,3) for x in r]}  zenith at 100 klux (sun white) {[round(1e5*v/b) for v,b in zip(views[0],sun)]}  10deg {[round(1e5*v/b) for v,b in zip(views[4],sun)]} 2deg {[round(1e5*v/b) for v,b in zip(views[5],sun)]}")
def soil(l): return .14+.04*min(max((l-450)/100,0),1)+.02*min(max((l-550)/60,0),1)  # the shader's ground, .20 .18 .14, as a spectrum
def spectral(el,aod,step=2,alb=None):
    idx=list(range(2,38,step)); ch=[(beta_r[i],beta_o[i],aod/1.2*(lam[i]/550)**-1.3) for i in idx]
    res=run(ch,el,aod,alb=alb and tuple(alb(lam[i]) for i in idx) or .3)
    def conv(vals):
        spec=[0]*48
        for i in range(48):  # linear interpolation over the computed wavelengths
            j=min(max((i-idx[0])/step,0),len(idx)-1.0001);a=int(j);spec[i]=SUN[i]*(vals[a]*(1-j+a)+vals[a+1]*(j-a))
        return rgb(spec)
    return conv([r[0] for r in res]),conv([r[1] for r in res]),[conv([r[2][k] for r in res]) for k in range(6)]
def three(el,aod,br,bo,ang=(1,1,1),alb=.3):
    res=run([(a*1e-3,b*1e-3,aod/1.2*m) for a,b,m in zip(br,bo,ang)],el,aod,alb=alb)
    return tuple(r[0] for r in res),tuple(r[1] for r in res),[tuple(r[2][k] for r in res) for k in range(6)]
RANGE=float(sys.argv[1]) if __name__=='__main__' and sys.argv[1:] else 54.; AOD=1.2*(3.912/RANGE-13.558e-3)  # optical depth of the haze, see haze_of in atmosphere.cpp
if __name__=='__main__':
    print('optical depth of the haze',round(AOD,4))
    eff=lambda f:[a/b for a,b in zip(rgb([f[i]*SUN[i] for i in range(48)]),s0)]
    mie=eff([(l/550)**-1.3 for l in lam]); print('haze per channel, relative to 550 nm, by the spectrum',[round(m,3) for m in mie]); mie=[.759,1,1.337]  # the shader's
    br,bo=[5.802,13.558,33.1],[.650,1.881,.085]  # the shader's too. The spectrum would give the "effective" ones above
    for el in (90,60,40,20):
        e=math.radians(el);ies=(.8+15.5*math.sqrt(math.sin(e)))/(127.5*math.exp(-.21/math.sin(e))*math.sin(e))
        print(f'IES {ies:.3f}'); show('three channels',*three(el,AOD,br,bo,mie),el); show('spectral',*spectral(el,AOD),el)
    # Sunlight at the ground, seen from 100 m, for a sun that is white above the air, relative to its luminance from overhead.
    def path(h,R=6360,r=6360.1):
        mu=math.sin(math.radians(h));top=-r*mu+math.sqrt(r*r*(mu*mu-1)+6460**2);n=20000;a=[0,0,0]
        for i in range(n):
            x=(i+.5)/n;t=top*x*x;dt=top*2*x/n;z=max(0,math.sqrt(r*r+t*t+2*r*mu*t)-R)
            for k,d in enumerate((math.exp(-z/8),math.exp(-z/1.2),max(0,1-abs(z-25)/15))): a[k]+=d*dt
        return a
    def beam3(p): return [math.exp(-(a*1e-3*p[0]+AOD/1.2*m*p[1]+o*1e-3*p[2])) for a,m,o in zip(br,mie,bo)]
    def beam(p): return eff([math.exp(-(beta_r[i]*p[0]+AOD/1.2*(lam[i]/550)**-1.3*p[1]+beta_o[i]*p[2])) for i in range(48)])
    top3,top=beam3(path(90)),beam(path(90))
    # Janiczek and DeYoung, Computer Programs for Sun and Moon Illuminance, USNO Circular 171 (1987), routine ATMOS: light
    # on level ground under an average clear sky, from measurements by Jones and Condit and by Brown. Direct, and all.
    def usno(h):
        u=math.sin(math.radians(h));X=753.66156;z=math.asin(X*math.cos(math.radians(h))/(X+1));M=X*(math.cos(z)-u)+math.cos(z)
        direct=math.exp(-.21*M);return direct/math.exp(-.21),133775*(direct*u+.0289*math.exp(-.042*M)*(1+(h+90)*u/57.2957795))
    for h in (90,60,45,40,20,10,5,3,2,1,0):
        a=[x/lum(top3) for x in beam3(path(h))];b=[x/lum(top) for x in beam(path(h))]
        print(f'sun at {h}: three channels',[round(x,4) for x in a],round(lum(a),4),'spectral',[round(x,4) for x in b],round(lum(b),4),'USNO',round(usno(h)[0],4))
    print('USNO, lux on level ground',[(h,float('%.3g'%usno(h)[1])) for h in (60,40,20,10,5,2,0,-3,-6,-9,-12)])
    # With the shader's ground.
    sun,E,v=three(40,AOD,br,bo,mie,(.20,.18,.14))
    print('sun at 40 degrees, 100 klx overhead, nits at',((90,0),(45,0),(45,90),(45,180),(10,90),(2,90)),[[round(1e5*c/lum(top3)) for c in x] for x in v])
    # How far the three channels are off with the same ground: sunlight, the whole sky and six directions of it.
    off=[[],[],[]]
    for el in (5,10,20,40,60,90):
        a,b=spectral(el,AOD,alb=soil),three(el,AOD,br,bo,mie,(.20,.18,.14))
        for x,y in [(a[0],b[0]),(a[1],b[1]),*zip(a[2],b[2])]:
            for k in range(3): off[k].append(math.log(y[k]/(x[k]/s0[k])))
    print('three channels off by, rms %',[round(100*math.sqrt(sum(x*x for x in o)/len(o)),1) for o in off],'mean %',[round(100*sum(o)/len(o),1) for o in off])
