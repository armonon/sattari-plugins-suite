# one small net scores "is this the tonic?" for each of 12 rotations: same weights for every key
import sys,time,numpy as np,torch,torch.nn as nn
src=open('/Users/lillypad/Projects/StemDeck-iPhone/scripts/train_keynet.py').read()
sys.argv=['x',sys.argv[1]];exec(src[:src.index('class Net')])
torch.set_num_threads(2)
R=np.stack([[rot(f,-k) for k in range(12)] for f in F])   # N,12,90: root k moved to 0
X=torch.tensor(R);Y=torch.tensor(root*2+minor)
def fitq(tr,h,drop,wd,ep):
    m=nn.Sequential(nn.Linear(90,h),nn.ReLU(),nn.Dropout(drop),nn.Linear(h,2)) if h else nn.Linear(90,2)
    mu=X[tr].mean((0,1));sd=X[tr].std((0,1))+1e-5
    o=torch.optim.Adam(m.parameters(),2e-3,weight_decay=wd);m.train();Z=(X[tr]-mu)/sd;y=Y[tr]
    for e in range(ep):
        for b in torch.randperm(len(tr)).split(64):
            o.zero_grad();nn.functional.cross_entropy(m(Z[b]).flatten(1),y[b]).backward();o.step()
    m.eval();return lambda t:m((X[t]-mu)/sd).flatten(1).argmax(1).numpy()
for h,drop,wd,ep in ((0,0,1e-2,60),(32,.4,1e-3,60),(64,.5,1e-2,60)):
  rng=np.random.default_rng(1)
  for size in (361,499,1069):
    r=[];t=time.time()
    for k in range(4):
        p=rng.permutation(N);te=p[:N//5];tr=p[N//5:][:size]
        with torch.no_grad(): pass
        f=fitq(torch.tensor(tr),h,drop,wd,ep)
        with torch.no_grad(): q=f(torch.tensor(te))
        ex=(q//2==root[te])&(q%2==minor[te]);r.append((100*ex.mean(),100*np.mean([mw(a//2,a%2,root[i],minor[i]) for a,i in zip(q,te)])))
    print(f'hidden {h}: {size} songs exact {np.mean([a for a,_ in r]):.1f} ({" ".join("%.0f"%a for a,_ in r)}) MIREX {np.mean([b for _,b in r]):.1f}  {(time.time()-t)/4:.0f}s',flush=True)
