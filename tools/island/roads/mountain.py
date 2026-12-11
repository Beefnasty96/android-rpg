import numpy as np, json, scipy.ndimage as nd
from skimage.graph import MCP_Geometric
P=json.load(open('plan.json')); reg=np.load('reg.npy')
d=np.load('/mnt/project-files/continent-map/data/draft1_world.npz')
H=d['H'];land=d['land'];lake=d['lake'];river=d['river'];bio=d['bio']
N=1200;CELL=0.7;MOU=8;ARC=1
P['paths']=[p for p in P['paths'] if not p[0].startswith('m-')]
P['mtowns']=[];P['mvill']=[]
yy,xx=np.mgrid[0:N,0:N]/N
# volcanic zone: Emberteeth range + Mt Kharos and its neighbour
volc=np.zeros((N,N),bool)
volc|=(bio==MOU)&(yy>0.64)
for cx,cy in [(0.47,0.84),(0.56,0.78)]: volc|=land&(np.hypot(xx-cx,yy-cy)<0.035)
volc=nd.binary_closing(volc,iterations=3)&land
# lava pools on higher volcanic ground
rng=np.random.default_rng(3)
cand=np.argwhere(volc&(H>700)); pools=[]
for k in rng.permutation(len(cand)):
    y,x=cand[k]
    if all(np.hypot(y-a,x-b)>9 for a,b,_ in pools): pools.append((int(y),int(x),int(rng.integers(2,6))))
    if len(pools)>=40: break
gy,gx=np.gradient(H,700); slope=np.hypot(gx,gy)
dlake=nd.distance_transform_edt(~lake)*CELL
ms=(bio==MOU)&~lake&~river&(dlake>=1.6)
score=np.exp(-slope/0.06)*np.clip((1900-H)/1200,0,1)*(1+np.exp(-nd.distance_transform_edt(~(lake|river))*CELL/3))
score[~ms]=0
existing=[tuple(s[2:]) for s in P['seats']]+[tuple(t) for t in P['towns']]+[tuple(v) for v in P['vill']]
def pick(mind,count,ex,extra=None):
    out=[];o=np.argsort(score.ravel())[::-1]
    for k in o:
        if len(out)>=count: break
        y,x=divmod(k,N)
        if extra is not None and not extra[y,x]: continue
        allp=np.array(ex+out,float)
        if (np.hypot(allp[:,0]-y,allp[:,1]-x)*CELL).min()<mind: continue
        out.append((int(y),int(x)))
    return out
# towns: 2 in Greyspine, 1 in volcanic Emberteeth; villages: 5 Greyspine, 3 Emberteeth
grey=(yy<0.62)&(xx<0.45)
mt=pick(22,2,existing,grey)+pick(22,1,existing,volc)
mv=pick(10,5,existing+mt,grey)+pick(18,3,existing+mt,volc)
# Sporehollow: towns and villages inside the mushroom forest itself
sscore=np.exp(-slope/0.03)*(1+2*np.exp(-nd.distance_transform_edt(~(lake|river))*CELL/3))
sscore[(bio!=5)|lake|river|(dlake<1.6)]=0
def spick(mind,count,ex):
    out=[];o=np.argsort(sscore.ravel())[::-1]
    for k in o:
        if len(out)>=count or sscore.flat[k]<=0: break
        y,x=divmod(k,N); allp=np.array(ex+out,float)
        if (np.hypot(allp[:,0]-y,allp[:,1]-x)*CELL).min()<mind: continue
        out.append((int(y),int(x)))
    return out
inspore=[p for p in existing if bio[p]==5]
print('already in mushroom forest:',len(inspore))
st=spick(18,3,existing+mt+mv); sv=spick(8,6,existing+mt+mv+st)
mt+=st; mv+=sv
P['mtowns']=mt;P['mvill']=mv
# connect via mountain roads to existing network
roadmask=np.zeros((N,N),bool)
for l,p in P['paths']:
    if l in('main','regional','pass'):
        a=np.array(p); roadmask[a[:,0],a[:,1]]=True
c=(1+60*slope+np.clip(H-1200,0,None)/300).astype(float); c[lake]+=80; c[river]+=4; c[~land]=np.inf
for lvl,pts in [('m-regional',mt),('m-track',mv)]:
    for y,x in pts:
        c2=c.copy(); c2[roadmask]*=0.3
        m=MCP_Geometric(c2); cc,_=m.find_costs([(y,x)])
        rc=np.where(roadmask,cc,np.inf); k=np.argmin(rc)
        p=m.traceback(divmod(k,N)); P['paths'].append((lvl,[list(map(int,q)) for q in p]))
        a=np.array(p); 
        if lvl=='m-regional': roadmask[a[:,0],a[:,1]]=True
P['pools']=pools
np.save('volc.npy',volc)
json.dump(P,open('plan.json','w'))
for y,x in mt+mv: print('town' if (y,x) in mt else 'vill', y,x,int(H[y,x]),'m', 'volcanic' if volc[y,x] else '')
print('volcanic km2',int(volc.sum()*0.49),'pools',len(pools))
