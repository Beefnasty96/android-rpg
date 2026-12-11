import numpy as np, json
from skimage.graph import MCP_Geometric
P=json.load(open('plan.json'))
d=np.load('/mnt/project-files/continent-map/data/draft1_world.npz');H=d['H'];land=d['land'];lake=d['lake'];river=d['river']
gy,gx=np.gradient(H,700); slope=np.hypot(gx,gy)
c=(1+60*slope+np.clip(H-1200,0,None)/300).astype(float); c[lake]+=80; c[river]+=4; c[~land]=np.inf
nm={s[0]:(s[2],s[3]) for s in P['seats']}
P['paths']=[p for p in P['paths'] if p[0]!='pass']
out=[]
for a,b in [('Mistharbor','Kettledeep'),('Ironhold','Mistharbor')]:
    m=MCP_Geometric(c); m.find_costs([nm[a]]); p=m.traceback(nm[b])
    P['paths'].append(('pass',[list(map(int,q)) for q in p]))
    hmax=max(H[y,x] for y,x in p); out.append((a,b,len(p)*0.7,int(hmax)))
    print(a,b,'~%d km, top %d m'%(len(p)*0.7*1.15,hmax))
json.dump(P,open('plan.json','w'))
