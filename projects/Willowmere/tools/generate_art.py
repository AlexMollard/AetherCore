"""Original Willowmere flat-shaded meshes. Standard library only; no external art."""
import json, math, struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PALETTE = {'grass':(.31,.48,.27), 'darkgrass':(.24,.37,.23), 'path':(.69,.57,.38),
 'stone':(.42,.49,.48), 'ore':(.30,.56,.64), 'wall':(.88,.76,.53), 'roof':(.56,.22,.16),
 'wood':(.30,.19,.13), 'leaf':(.24,.47,.25), 'leaflight':(.43,.61,.29),
 'cream':(.98,.88,.65), 'blue':(.21,.47,.62), 'skin':(.83,.61,.41), 'slime':(.39,.70,.42),
 'eye':(.10,.18,.18), 'gold':(.96,.69,.28), 'flower':(.87,.55,.57)}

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
 def save(self,name):
  data=bytearray(); views=[]; accessors=[]; meshes=[]; mats=[]
  for color,vertices in self.parts.items():
   while len(data)%4:data.append(0)
   start=len(data)
   for v in vertices:data.extend(struct.pack('<6f',*v))
   view=len(views); views.append({'buffer':0,'byteOffset':start,'byteLength':len(data)-start,'byteStride':24,'target':34962})
   pos=len(accessors); accessors.extend([{'bufferView':view,'byteOffset':0,'componentType':5126,'count':len(vertices),'type':'VEC3','min':[min(v[i] for v in vertices) for i in range(3)],'max':[max(v[i] for v in vertices) for i in range(3)]},{'bufferView':view,'byteOffset':12,'componentType':5126,'count':len(vertices),'type':'VEC3'}])
   mats.append({'name':color,'pbrMetallicRoughness':{'baseColorFactor':[*PALETTE[color],1],'roughnessFactor':.93,'metallicFactor':0},'doubleSided':False})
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

def main():
 world=json.loads((ROOT/'assets/world/world.json').read_text())
 m=Mesh(); m.box((0,-.4,0),(49,.8,49),'darkgrass'); m.box((0,-.04,0),(48,.12,48),'grass')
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
 # Fountain, garden beds, fence, flower clusters and boundary trees keep silhouettes readable.
 m.box((3,.25,-1),(2,.5,2),'stone');m.box((3,.53,-1),(1.6,.10,1.6),'blue');m.box((3,1,-1),(.35,1.6,.35),'cream')
 for i in range(13):
  x=-20+i*3.2
  m.box((x,.65,-17),(.2,1.3,.2),'wood')
  if i<12:m.box((x+1.6,.8,-17),(3.2,.13,.13),'wood')
 for i in range(26):
  x=-18+(i*7%37); z=-15+(i*11%33)
  if abs(x)<3 or any(b['minX']-1<x<b['maxX']+1 and b['minZ']-1<z<b['maxZ']+1 for b in world['buildings']):continue
  m.box((x,.12,z),(.20,.3,.20),'leaf');m.ball((x,.35,z),(.22,.18,.22),'flower' if i%2 else 'gold',5)
 for x,z in [(-20,-10),(-19,1),(-18,15),(-12,19),(1,21),(9,20),(20,16),(21,4),(18,-14)]:
  m.box((x,1,z),(.65,2,.65),'wood');m.ball((x,3,z),(1.8,2.2,1.8),'leaf');m.ball((x+.5,4,z),(1.2,1.6,1.2),'leaflight')
 colors=m.save('Village');scene="[scene]\nversion = 16\nkind = '3d'\nfeatures = ['meshes_3d','lighting_3d']\n[environment]\nambient = [0.27,0.30,0.25]\nsun_direction = [-0.4,0.8,0.3]\nsun_color = [1.0,0.88,0.69]\nsun_intensity = 2.2\nsky_horizon = [0.74,0.82,0.76]\nsky_zenith = [0.31,0.52,0.66]\n"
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
