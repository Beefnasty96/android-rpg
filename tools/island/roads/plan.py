import numpy as np, scipy.ndimage as nd, json, sys
from skimage.graph import MCP_Geometric
d=np.load('/mnt/project-files/continent-map/data/draft1_world.npz')
H=d['H'];land=d['land'];lake=d['lake'];river=d['river'];bio=d['bio'];acc=d['acc']
N=1200;CELL=0.7
OCEAN,ARC,FOR,PLA,SWA,MUS,DES,JUN,MOU=range(9)
water=lake|river
gy,gx=np.gradient(H,CELL*1000)
slope=np.hypot(gx,gy)
# ---- road cost ----
bm=np.array([np.inf,1.5,1.2,1.0,2.2,1.5,1.3,1.8,1.6])
cost=bm[bio]*(1+40*slope**1.2*10)+np.clip(H-600,0,None)/400
cost=cost.astype(np.float64)
dlake=nd.distance_transform_edt(~lake)*CELL
cost[river]+=6; cost[lake]+=80; cost[(dlake>0)&(dlake<1.5)]+=12; cost[~land]=np.inf
# ---- settlement suitability ----
dwater=nd.distance_transform_edt(~water)*CELL
dcoast=nd.distance_transform_edt(land)*CELL
bigriver=river&(acc>800)
dbig=nd.distance_transform_edt(~bigriver)*CELL
flat=np.exp(-slope/0.03)
bfac=np.array([0,0.35,0.8,1.0,0.45,0.5,0.15,0.55,0.3])[bio]
suit=flat*bfac*(0.35+np.exp(-dwater/3)+0.5*np.exp(-dbig/4)+0.6*np.exp(-np.abs(dcoast-1.5)/2))
suit*=np.clip((1400-H)/800,0,1)
des=bio==DES; suit[des]*=np.where(dbig[des]<4,5,0.05)  # desert towns only on the river
suit[~land|water]=0
suit[dlake<1.6]=0   # 3D lake shores wander up to ~1 km past the design grid
X=lambda fx:int(fx*N)
SEATS=[ # name, region, fx, fy
("Aldmere","The Crownlands",0.50,0.50),
("Hrimgard","West Frostmarch",0.40,0.20),
("Skalvik","East Frostmarch",0.62,0.14),
("Ulfsey","Isle of Ulfsey",0.88,0.15),
("Ironhold","North Greyspine",0.36,0.33),
("Kettledeep","South Greyspine",0.37,0.49),
("Mossbridge","West Elderwood",0.47,0.34),
("Thornwick","East Elderwood",0.63,0.32),
("Mirrowford","Mirrow Vale",0.56,0.42),
("Gullhaven","Eastreach",0.71,0.45),
("Gloamcap","Sporehollow",0.60,0.52),
("Harrowfield","Southmeadows",0.45,0.61),
("Mistharbor","Rainwood Coast",0.27,0.56),
("Kelpmoor","Kelp Isle",0.20,0.34),
("Bellmoor","The Murkfen",0.66,0.66),
("Sunwater","River Saltwaste",0.56,0.73),
("Cinderhall","Emberteeth",0.40,0.71),
("Vinehollow","Western Wilds",0.33,0.80),
("Kharos Gate","Kharos Foothills",0.44,0.88),
("Coralmouth","Verdant Coast",0.62,0.90),
]
yy,xx=np.mgrid[0:N,0:N]
seats=[]
for nm,rg,fx,fy in SEATS:
    cx,cy=X(fx),X(fy); r=int(22/CELL)
    win=suit[max(0,cy-r):cy+r,max(0,cx-r):cx+r].copy()
    wy,wx=np.mgrid[0:win.shape[0],0:win.shape[1]]
    win*=np.exp(-((wy+max(0,cy-r)-cy)**2+(wx+max(0,cx-r)-cx)**2)/(2*(r*0.6)**2))
    iy,ix=np.unravel_index(np.argmax(win),win.shape)
    seats.append((nm,rg,iy+max(0,cy-r),ix+max(0,cx-r)))
# ---- regions: cheapest travel from each seat ----
INF=1e18
best=np.full((N,N),INF);reg=np.full((N,N),-1)
seatcost={}
for i,(nm,rg,y,x) in enumerate(seats):
    c2=cost.copy(); c2[~np.isfinite(c2)]=-1
    m=MCP_Geometric(np.where(c2<0,np.inf,c2)) if False else MCP_Geometric(cost)
    cc,_=m.find_costs([(y,x)])
    seatcost[i]=(m,cc)
    upd=cc<best; best[upd]=cc[upd]; reg[upd]=i
# islands unreachable: nearest seat by distance
pts=np.array([(s[2],s[3]) for s in seats])
un=land&(reg<0)
if un.any():
    uy,ux=np.nonzero(un)
    dd=((uy[:,None]-pts[None,:,0])**2+(ux[:,None]-pts[None,:,1])**2)
    reg[uy,ux]=dd.argmin(1)
np.save('/home/user/roads/reg.npy',reg)
# ---- main roads: MST over seats + extra loops ----
n=len(seats); C=np.full((n,n),np.inf)
for i in range(n):
    cc=seatcost[i][1]
    for j in range(n): C[i,j]=cc[seats[j][2],seats[j][3]]
import itertools
edges=sorted((C[i,j],i,j) for i,j in itertools.combinations(range(n),2) if np.isfinite(C[i,j]))
par=list(range(n))
def f(a):
    while par[a]!=a: a=par[a]
    return a
mst=[]
for c,i,j in edges:
    if f(i)!=f(j): par[f(i)]=f(j); mst.append((i,j))
# loops: add edge if graph detour > 1.6x direct
import heapq
def gdist(es,a,b):
    adj={k:[] for k in range(n)}
    for i,j in es: adj[i].append((C[i,j],j)); adj[j].append((C[i,j],i))
    D={a:0};h=[(0,a)]
    while h:
        dd,u=heapq.heappop(h)
        if u==b: return dd
        if dd>D.get(u,1e30): continue
        for w,v in adj[u]:
            if dd+w<D.get(v,1e30): D[v]=dd+w; heapq.heappush(h,(dd+w,v))
    return np.inf
main=list(mst)
for c,i,j in edges:
    if (i,j) in main or (j,i) in main: continue
    if c<C[0].max() and gdist(main,i,j)>1.7*c: main.append((i,j))
roadmask=np.zeros((N,N),np.uint8)  # 3 main,2 regional,1 track
paths=[]
def trace(i,yx):
    m=seatcost[i][0]; return m.traceback(yx)
idx={s[0]:k for k,s in enumerate(seats)}
for a,b in [('Mistharbor','Kettledeep'),('Ironhold','Hrimgard')]:
    e=(idx[a],idx[b])
    if e not in main and e[::-1] not in main: main.append(e)
main.sort(key=lambda e:(0 if 0 in e else 1, C[e]))
for i,j in main:
    c2=cost.copy(); c2[roadmask>0]*=0.45
    m=MCP_Geometric(c2); m.find_costs([(seats[i][2],seats[i][3])])
    p=m.traceback((seats[j][2],seats[j][3]))
    paths.append(('main',p))
    for y,x in p: roadmask[y,x]=3
# unreachable seats -> ferry list
ferries=[]
for j in range(n):
    if not any(j in e for e in main): ferries.append(j)
# ---- towns and villages ----
dseat=np.full((N,N),1e9)
for _,_,y,x in seats: dseat=np.minimum(dseat,np.hypot(yy-y,xx-x)*CELL)
def pick(score,mind,count,existing):
    s=score.copy(); out=[]
    taken=np.array(existing,float).reshape(-1,2)
    order=np.argsort(s.ravel())[::-1]
    for k in order:
        if len(out)>=count or s.flat[k]<=0.02: break
        y,x=divmod(k,N)
        allp=np.vstack([taken]+([np.array(out,float)] if out else []))
        if allp.size and (np.hypot(allp[:,0]-y,allp[:,1]-x)*CELL).min()<mind: continue
        out.append((y,x))
    return out
seatyx=[(s[2],s[3]) for s in seats]
towns=pick(suit,float(sys.argv[3]) if len(sys.argv)>3 else 32,int(sys.argv[1]) if len(sys.argv)>1 else 60,seatyx)
vill=pick(suit,float(sys.argv[4]) if len(sys.argv)>4 else 13,int(sys.argv[2]) if len(sys.argv)>2 else 260,seatyx+towns)
# regional roads: each town to cheapest existing road (main or earlier regional)
def connect(points,level,factor):
    for (y,x) in points:
        c2=cost.copy(); c2[roadmask>0]*=factor
        m=MCP_Geometric(c2); cc,_=m.find_costs([(y,x)])
        rc=np.where(roadmask>0,cc,np.inf); k=np.argmin(rc)
        if not np.isfinite(rc.flat[k]): ferries.append(('pt',y,x)); continue
        p=m.traceback(divmod(k,N)); paths.append((level,p))
        for a,b in p:
            if roadmask[a,b]==0: roadmask[a,b]={'regional':2,'track':1}[level]
# towns ordered by distance to roads so network grows outward
connect(sorted(towns,key=lambda t:dseat[t]),'regional',0.35)
# villages: one shared multi-source run is faster: road cells as sources
c2=cost.copy(); c2[roadmask>0]*=0.3
src=list(zip(*np.nonzero(roadmask>0)))
m=MCP_Geometric(c2); cc,_=m.find_costs(src)
for (y,x) in vill:
    if not np.isfinite(cc[y,x]): continue
    p=m.traceback((y,x)); paths.append(('track',p))
json.dump(dict(seats=[(a,b,int(y),int(x)) for a,b,y,x in seats],towns=[(int(a),int(b)) for a,b in towns],
  vill=[(int(a),int(b)) for a,b in vill],paths=[(l,[(int(a),int(b)) for a,b in p]) for l,p in paths],
  ferries=[f if isinstance(f,int) else list(map(int,f[1:])) for f in ferries],main=main),open('/home/user/roads/plan.json','w'))
np.save('/home/user/roads/suit.npy',suit)
print('seats',len(seats),'main edges',len(main),'towns',len(towns),'vill',len(vill),'ferries',ferries)
