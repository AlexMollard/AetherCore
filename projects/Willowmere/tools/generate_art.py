"""Original Willowmere flat-shaded meshes. Standard library only; no external art."""
import json, math, random, struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PALETTE = {'grass':(.31,.48,.27), 'darkgrass':(.24,.37,.23), 'path':(.69,.57,.38),
 'stone':(.42,.49,.48), 'ore':(.30,.56,.64), 'wall':(.88,.76,.53), 'roof':(.56,.22,.16),
 'wood':(.30,.19,.13), 'leaf':(.24,.47,.25), 'leaflight':(.43,.61,.29),
 'cream':(.98,.88,.65), 'blue':(.21,.47,.62), 'skin':(.83,.61,.41), 'slime':(.39,.70,.42),
 'eye':(.10,.18,.18), 'gold':(.96,.69,.28), 'flower':(.87,.55,.57),
 'water':(.10,.36,.42), 'shallow':(.24,.56,.56), 'sand':(.80,.69,.46), 'cobble':(.58,.50,.38),
 'tile':(.66,.29,.19), 'pine':(.13,.31,.24), 'pinelight':(.20,.42,.29), 'soil':(.36,.25,.17),
 'lamp':(1,.84,.48), 'canvas':(.80,.32,.24)}
# Written as screen colours; materials want linear light.
PALETTE = {name:tuple(round(c**2.2,3) for c in color) for name,color in PALETTE.items()}

class Mesh:
 def __init__(self): self.parts={}
 def triangle(self,a,b,c,color):
  u=[b[i]-a[i] for i in range(3)]; v=[c[i]-a[i] for i in range(3)]
  n=[u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]]
  length=math.sqrt(sum(x*x for x in n)) or 1
  self.parts.setdefault(color,[]).extend([(*p,*(x/length for x in n)) for p in (a,b,c)])
 def box(self,c,s,color):
  p=[tuple(c[j]+s[j]*v[j]/2 for j in range(3)) for v in [(-1,-1,-1),(1,-1,-1),(1,1,-1),(-1,1,-1),(-1,-1,1),(1,-1,1),(1,1,1),(-1,1,1)]]
  for face in [(0,3,2,1),(4,5,6,7),(0,4,7,3),(1,2,6,5),(3,7,6,2),(0,1,5,4)]:
   a,b,d,e=(p[i] for i in face); self.triangle(a,b,d,color); self.triangle(a,d,e,color)
 def ball(self,c,s,color,n=7):
  for j in range(4):
   a=-math.pi/2+j*math.pi/4; b=a+math.pi/4
   for i in range(n):
    def p(lat,k):
     t=2*math.pi*k/n
     return(c[0]+s[0]*math.cos(lat)*math.cos(t),c[1]+s[1]*math.sin(lat),c[2]+s[2]*math.cos(lat)*math.sin(t))
    self.triangle(p(a,i),p(b,i),p(b,i+1),color); self.triangle(p(a,i),p(b,i+1),p(a,i+1),color)
 def roof(self,x,z,w,d):
  p=[(x-w/2,3,z-d/2),(x+w/2,3,z-d/2),(x,5,z-d/2),(x-w/2,3,z+d/2),(x+w/2,3,z+d/2),(x,5,z+d/2)]
  for a,b,c in [(0,2,1),(3,4,5),(0,3,5),(0,5,2),(2,5,4),(2,4,1)]: self.triangle(p[a],p[b],p[c],'roof')
  # Every other course of tiles stands proud, so the slope catches the light in bands.
  for side in (-1,1):
   for i in range(1,8,2):
    lo,hi=i/8,(i+1)/8
    q=[(x+side*w/2*(1-t),3+2*t+.05,zz) for t in (lo,hi) for zz in (z-d/2-.04,z+d/2+.04)]
    order=(0,1,3,2) if side>0 else (0,2,3,1)
    a,b,c,e=(q[k] for k in order); self.triangle(a,c,b,'tile'); self.triangle(a,e,c,'tile')
  self.box((x,5.06,z),(.4,.2,d+.2),'wood')
 def cone(self,c,r,h,color,n=7):
  for i in range(n):
   p=[(c[0]+r*math.cos(2*math.pi*k/n),c[1],c[2]+r*math.sin(2*math.pi*k/n)) for k in (i,i+1)]
   self.triangle(p[0],(c[0],c[1]+h,c[2]),p[1],color); self.triangle(p[0],p[1],c,color)
 def save(self,name):
  data=bytearray(); views=[]; accessors=[]; meshes=[]; mats=[]
  for color,vertices in self.parts.items():
   while len(data)%4:data.append(0)
   start=len(data)
   for v in vertices:data.extend(struct.pack('<6f',*v))
   view=len(views); views.append({'buffer':0,'byteOffset':start,'byteLength':len(data)-start,'byteStride':24,'target':34962})
   pos=len(accessors); accessors.extend([{'bufferView':view,'byteOffset':0,'componentType':5126,'count':len(vertices),'type':'VEC3','min':[min(v[i] for v in vertices) for i in range(3)],'max':[max(v[i] for v in vertices) for i in range(3)]},{'bufferView':view,'byteOffset':12,'componentType':5126,'count':len(vertices),'type':'VEC3'}])
   # The importer will not overwrite a material another model shares, so a palette change needs new names.
   mats.append({'name':'village_'+color,'pbrMetallicRoughness':{'baseColorFactor':[*PALETTE[color],1],'roughnessFactor':.93,'metallicFactor':0},'doubleSided':False})
   meshes.append({'name':color,'primitives':[{'attributes':{'POSITION':pos,'NORMAL':pos+1},'material':len(mats)-1}]})
  folder=ROOT/'assets/models'; folder.mkdir(parents=True,exist_ok=True)
  (folder/f'{name}.bin').write_bytes(data)
  doc={'asset':{'version':'2.0','generator':'Willowmere original procedural art'},'buffers':[{'uri':f'{name}.bin','byteLength':len(data)}],'bufferViews':views,'accessors':accessors,'materials':mats,'meshes':meshes,'nodes':[{'mesh':i} for i in range(len(meshes))],'scenes':[{'nodes':list(range(len(meshes)))}],'scene':0}
  (folder/f'{name}.gltf').write_text(json.dumps(doc,separators=(',',':')))
  return list(self.parts)

def mesh_entities(name,colors,parent=None):
 result=''
 for i,color in enumerate(colors):
  result+=f"\n[[entities]]\nname = '{name} {color}'\nposition = [0,0,0]\nscale = [1,1,1]\n"
  if parent is not None: result+=f'parent = {parent}\n'
  result+=f"[entities.mesh]\nkind = 'model'\npath = 'project://assets/models/{name}.gltf'\nindex = {i}\n[entities.material]\nbase_color = [{','.join(str(v) for v in PALETTE[color])},1]\nroughness = 0.93\nmetallic = 0\n"
 return result

def prefab(name,mesh):
 colors=mesh.save(name); folder=ROOT/'assets/prefabs'; folder.mkdir(parents=True,exist_ok=True)
 (folder/f'{name}.prefab.toml').write_text("[scene]\nversion = 16\nkind = '3d'\nfeatures = ['meshes_3d','lighting_3d']\n[[entities]]\nname = '"+name+"'\nposition = [0,0,0]\n"+mesh_entities(name,colors,0))

def round_tree(m,x,z,s):
 m.box((x,1*s,z),(.6*s,2*s,.6*s),'wood');m.ball((x,2.8*s,z),(1.7*s,1.7*s,1.7*s),'leaf')
 m.ball((x+.7*s,3.5*s,z+.5*s),(1.1*s,1.1*s,1.1*s),'leaflight');m.ball((x-.8*s,3.3*s,z-.3*s),(1*s,1*s,1*s),'leaf')
def pine(m,x,z,s):
 m.box((x,.6*s,z),(.4*s,1.2*s,.4*s),'wood')
 for i in range(4):m.cone((x,(.9+i*.95)*s,z),(1.5-i*.33)*s,1.7*s,'pinelight' if i%2 else 'pine')
def lamp(m,x,z):
 m.box((x,1.1,z),(.14,2.2,.14),'wood');m.box((x,2.35,z),(.36,.42,.36),'lamp');m.box((x,2.62,z),(.5,.12,.5),'wood')

def shore(m,rng):
 # The village stands on an island. Ragged turf and sand hide the square the world is measured in.
 m.box((0,-1.5,0),(170,.1,170),'water')
 for side in range(4):
  for i in range(13):
   along=-24+i*4; out=rng.uniform(.6,2.6)
   for reach,y,h,color in ((out,-.42,.72,'darkgrass'),(out+1.5,-1.15,.5,'sand'),(out+2.7,-1.42,.07,'shallow')):
    # Neighbours overlap, so each sits a hair lower than the last to keep their tops from fighting.
    y-=(i%2)*.02+(side%2)*.01; c=24+reach/2-.5; s=reach+1
    if side<2:m.box(((c if side else -c),y,along),(s,h,5.2),color)
    else:m.box((along,y,(c if side==3 else -c)),(5.2,h,s),color)

def dressing(m,world,rng):
 # shortcut: dressing is scenery the server does not know about, so it stays low or off the walking routes. Add it to world.json if it ever needs to block.
 taken=[(b['minX']-1.4,b['minZ']-1.4,b['maxX']+1.4,b['maxZ']+1.8) for b in world['buildings']]
 taken+=[(-2.2,-18,2.2,20),(-17,-3.2,17,1.2),(-2,8.2,18.3,11.8)]
 for thing in world['resources']+[world['guide'],world['slime']]:taken.append((thing['x']-1.6,thing['z']-1.6,thing['x']+1.6,thing['z']+1.6))
 free=lambda x,z:not any(a<x<c and b<z<d for a,b,c,d in taken)
 # Cobbles worn into the lanes.
 for _ in range(150):
  lane=rng.choice(((-1.3,-16.5,1.3,18.5),(-15.5,-2.3,15.5,.3),(0,9,17,11)))
  x,z=rng.uniform(lane[0],lane[2]),rng.uniform(lane[1],lane[3])
  m.box((x,.075,z),(rng.uniform(.25,.6),.08,rng.uniform(.25,.5)),'cobble')
 for _ in range(420):
  x,z=rng.uniform(-23,23),rng.uniform(-23,23)
  if not free(x,z):continue
  for k in range(3):m.cone((x+rng.uniform(-.25,.25),.02,z+rng.uniform(-.25,.25)),.09,rng.uniform(.25,.55),'leaflight' if k else 'leaf',3)
 for _ in range(46):
  x,z=rng.uniform(-22,22),rng.uniform(-22,22)
  if not free(x,z):continue
  color=rng.choice(('flower','gold','cream'))
  for _ in range(4):
   fx,fz=x+rng.uniform(-.7,.7),z+rng.uniform(-.7,.7)
   m.box((fx,.14,fz),(.07,.28,.07),'leaf');m.ball((fx,.34,fz),(.15,.12,.15),color,5)
 for b in world['buildings']:
  # A bed of flowers under each window, and a lit lantern by the door.
  x=(b['minX']+b['maxX'])/2; z=b['maxZ']
  for side in (-1.9,1.9):
   m.box((x+side,.2,z+.55),(1.5,.4,.55),'wood');m.box((x+side,.41,z+.55),(1.3,.06,.4),'soil')
   for i in range(5):m.ball((x+side-.5+i*.25,.55,z+.55),(.16,.16,.16),('flower','cream','gold')[i%3],5)
  m.box((x+.85,2.2,z+.26),(.24,.34,.24),'lamp');m.box((x,2.35,z+.45),(1.9,.12,.8),'tile')
 # The store's awning, crates and barrels.
 m.box((-9,2.62,11.75),(4.8,.12,1.4),'canvas')
 for i in range(4):m.box((-10.8+i*1.2,2.70,11.75),(.6,.06,1.42),'cream')
 for x,z,s in ((-5.3,10.4,.8),(-5.2,9.5,.65),(-5.35,10.3,.0)):
  if s:m.box((x,s/2,z),(s,s,s),'wood');m.box((x,s+.02,z),(s*.8,.06,s*.8),'gold')
 # A kitchen garden behind the cottage.
 for row in range(4):
  m.box((16,.08,-13+row*1.3),(6,.16,.7),'soil')
  for i in range(8):m.ball((13.4+i*.75,.3,-13+row*1.3),(.24,.26,.24),'leaflight' if row%2 else 'leaf',5)
 # A jetty reaches over the water from the end of the south lane, with a rowing boat beside it.
 for i in range(9):m.box((0,-.28,20+i*1.05),(2.2,.12,.95),'wood')
 for i in range(4):
  for side in (-1.05,1.05):m.box((side,-.55,21+i*2.4),(.2,1.7,.2),'wood')
 m.box((2.6,-1.25,26),(1.5,.35,3.4),'wood');m.box((2.6,-1.02,26),(1.1,.1,2.9),'path')
 for z in (25.2,26.6):m.box((2.6,-.9,z),(1.5,.1,.35),'cobble')
 for x,z in ((-2.3,-3),(5.4,.9),(-2.3,8.2),(2.3,17.5),(14.5,-3)):lamp(m,x,z)
 for x,z,s in ((-21,-19,1.2),(-17.5,-20.5,1),(-12.5,-20,1.25),(-7,-21,1.05),(6,-20.5,1.15),(11,-21,1.3),(16,-19.8,1.1),(21,-20,1.25),(-22,-5,1),(-22,8,1.15),(22,-9,1.1),(22,10,1.05),(-20,20,1.15),(21,21,1.2)):pine(m,x,z,s)
 for x,z,s in ((-16,-15,1),(-15.5,-6.5,.85),(-18,3,1.05),(-16.5,10,.9),(-15,17.5,1.05),(-7,17,.95),(-9,21.5,.9),(7,20.5,1),(14,19.5,.95),(20.5,15,1),(20,3.5,1.05),(18,-7,.95),(3.6,-13,.9),(-3.9,-13.5,.95)):round_tree(m,x,z,s)
 for _ in range(60):
  x,z=rng.uniform(-23,23),rng.uniform(-23,23)
  if not free(x,z) or max(abs(x),abs(z))<14:continue
  if rng.random()<.35:m.ball((x,.18,z),(rng.uniform(.3,.7),.35,rng.uniform(.3,.6)),'stone',6)
  else:m.ball((x,.35,z),(rng.uniform(.5,.9),.55,rng.uniform(.5,.8)),rng.choice(('leaf','leaflight','pine')),6)

def main():
 world=json.loads((ROOT/'assets/world/world.json').read_text())
 rng=random.Random(12); m=Mesh(); shore(m,rng); m.box((0,-.4,0),(49,.8,49),'darkgrass'); m.box((0,-.04,0),(48,.12,48),'grass')
 # Broad golden village lanes and a path to the meadow.
 m.box((0,.04,1),(3,.10,36),'path'); m.box((0,.05,-1),(32,.10,3),'path'); m.box((8,.05,10),(19,.10,2.5),'path')
 for b in world['buildings']:
  x=(b['minX']+b['maxX'])/2; z=(b['minZ']+b['maxZ'])/2; w=b['maxX']-b['minX']; d=b['maxZ']-b['minZ']
  m.box((x,1.5,z),(w,3,d),'wall');m.box((x,.2,z),(w+.3,.4,d+.3),'stone'); m.roof(x,z,w+.7,d+.7)
  for xx in (-w/2+.15,w/2-.15):m.box((x+xx,1.5,z+d/2+.02),(.22,3,.16),'wood')
  m.box((x,1.05,z+d/2+.10),(1.2,2.1,.20),'wood')
  for xx in (-1.9,1.9):
   m.box((x+xx,1.8,z+d/2+.10),(.95,1,.20),'blue');m.box((x+xx,1.8,z+d/2+.23),(.07,1,.04),'cream');m.box((x+xx,1.8,z+d/2+.23),(.95,.07,.04),'cream')
  m.box((x+1.8,4,z-1.5),(.6,2,.7),'stone')
 # Fountain, garden beds, fence, flower clusters keep silhouettes readable.
 m.box((3,.25,-1),(2,.5,2),'stone');m.box((3,.53,-1),(1.6,.10,1.6),'blue');m.box((3,1,-1),(.35,1.6,.35),'cream')
 for i in range(13):
  x=-20+i*3.2
  m.box((x,.65,-17),(.2,1.3,.2),'wood')
  if i<12:m.box((x+1.6,.8,-17),(3.2,.13,.13),'wood')
 for i in range(26):
  x=-18+(i*7%37); z=-15+(i*11%33)
  if abs(x)<3 or any(b['minX']-1<x<b['maxX']+1 and b['minZ']-1<z<b['maxZ']+1 for b in world['buildings']):continue
  m.box((x,.12,z),(.20,.3,.20),'leaf');m.ball((x,.35,z),(.22,.18,.22),'flower' if i%2 else 'gold',5)
 dressing(m,world,rng)
 colors=m.save('Village');scene="[scene]\nversion = 16\nkind = '3d'\nfeatures = ['meshes_3d','lighting_3d']\n[environment]\nambient = [0.30,0.36,0.42]\nsun_direction = [-0.62,0.62,0.34]\nsun_color = [1.0,0.82,0.58]\nsun_intensity = 4.2\nsky_horizon = [0.74,0.82,0.76]\nsky_zenith = [0.31,0.52,0.66]\n"
 scene+="\n[[entities]]\nname = 'Willowmere Client'\nposition = [0,0,0]\n[[entities.scripts]]\ntype = 'WillowmereClient'\n"+mesh_entities('Village',colors)
 folder=ROOT/'scenes';folder.mkdir(exist_ok=True);(folder/'Willowmere.scene.toml').write_text(scene)
 tree=Mesh();tree.box((0,1,0),(.6,2,.6),'wood');tree.ball((0,2.7,0),(1.25,1.65,1.25),'leaf');tree.ball((.25,3.5,0),(.9,1.1,.9),'leaflight');prefab('WillowTree',tree)
 rock=Mesh();rock.ball((0,.65,0),(1.1,.8,.9),'stone');rock.ball((.3,1.1,.25),(.35,.4,.25),'ore');prefab('CopperRock',rock)
 for name,color in [('Traveller','blue'),('Guide','gold')]:
  a=Mesh();a.box((-.19,.35,0),(.25,.7,.3),'wood');a.box((.19,.35,0),(.25,.7,.3),'wood');a.box((0,1,0),(.72,.8,.42),color);a.ball((0,1.67,0),(.32,.34,.29),'skin');a.box((0,1.94,0),(.8,.12,.62),color);a.box((0,2.05,0),(.48,.22,.43),color);a.box((.48,1,0),(.17,.65,.20),'skin');a.box((-.48,1,0),(.17,.65,.20),'skin');prefab(name,a)
 slime=Mesh();slime.ball((0,.55,0),(.8,.65,.75),'slime');slime.ball((-.25,.77,.65),(.09,.1,.06),'eye');slime.ball((.25,.77,.65),(.09,.1,.06),'eye');prefab('MeadowSlime',slime)
 marker=Mesh()
 for i in range(12):
  t=i*math.pi/6; marker.box((.55*math.cos(t),.09,.55*math.sin(t)),(.18,.07,.18),'gold')
 prefab('ClickMarker',marker)
 print('Generated original Village + 6 prefab glTF assets and shared scene.')

if __name__=='__main__':main()
