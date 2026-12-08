import trimesh, numpy as np
from shapely.geometry import box as sbox
from trimesh.creation import extrude_polygon
import os
OUT=os.path.dirname(os.path.abspath(__file__))+'/'
def B(x0,x1,y0,y1,z0,z1):
    return trimesh.creation.box(bounds=[[x0,y0,z0],[x1,y1,z1]])
def cyl(x,y,z0,z1,d):
    c=trimesh.creation.cylinder(radius=d/2,height=z1-z0,sections=32); c.apply_translation([x,y,(z0+z1)/2]); return c
def U(*a): return trimesh.boolean.union(list(a),engine='manifold')
def D(a,*b): return trimesh.boolean.difference([a]+list(b),engine='manifold')

# ---------------- parametros (mm) ----------------
WX=65.0                    # ancho del cuerpo original
Y0=25.0                    # borde trasero del cuerpo de teclas
WALL=2.1; R=3.0
BOARD_L=36.37; BOARD_W=20.32
LANE=3.5                   # carril libre junto a la pared para los cables
CAV_W=BOARD_W+0.5+LANE     # profundidad (Y) de la cavidad
Y_CAV_END=Y0+CAV_W
END_WALL=3.6
Y_END=Y_CAV_END+END_WALL
FLOOR=1.2; SEAT=10.6; HE=15.3; LID_T=1.6; POST=2.2
# ---------------- cuerpo original sin la oreja ----------------
orig=D(trimesh.load(OUT+'key.stl'),B(WX,80,-1,26,-1,30))
# canal de cables bajo los 3 bolsillos, con salida hacia la extension (izquierda)
# ranura para la lengueta de la tapa en la pared trasera
# ---------------- extension hacia atras (+Y) ----------------
rr=sbox(0,Y0,WX,Y_END).buffer(-R).buffer(R)
poly=rr.union(sbox(0,Y0-2,WX,Y0+10))
ext=extrude_polygon(poly,HE)
ext=D(ext,B(WALL,WX-WALL,Y0,Y_CAV_END,FLOOR,HE+1))
bx1=WX-WALL-0.6; bx0=bx1-BOARD_L            # placa con USB hacia +X
by1=Y_CAV_END-0.25; by0=by1-BOARD_W          # placa pegada al fondo
posts=[]
for xa,xb in ((bx0-0.3,bx0-0.3+POST),):      # sin pies en el extremo USB (chocaban con los botones)
    for ya,yb in ((by0-0.2,by0-0.2+POST),(Y_CAV_END-POST,Y_CAV_END+.01)):
        posts.append(B(xa,xb,ya,yb,FLOOR-.01,SEAT))
USBC_H=3.3
ycen0=(Y_CAV_END-0.25-BOARD_W+Y_CAV_END-0.25)/2
posts.append(B(bx1-5.5,bx1-2.0,ycen0-2.5,ycen0+2.5,FLOOR-.01,SEAT-USBC_H-0.3))   # apoyo bajo el conector
LIP_TOP=SEAT+0.9            # llega hasta el canto del PCB, sin tocar el vidrio del LCD
stops=[B(bx0-1.3,bx0-0.3,by0-1.4,by0+POST,FLOOR-.01,LIP_TOP),               # tope X, lado carril
       B(bx0-1.3,bx0-0.3,Y_CAV_END-POST,Y_CAV_END+.01,FLOOR-.01,LIP_TOP),   # tope X, lado pared
       B(bx0-0.3,bx0-0.3+POST,by0-1.4,by0-0.2,FLOOR-.01,LIP_TOP)]           # tope Y, lado carril
posts+=stops
ext=U(ext,*posts)
ycen=(by0+by1)/2
ext=D(ext,B(WX-WALL-1,WX+1,ycen-5.5,ycen+5.5,5.8,12.4),            # USB-C de la placa
      cyl(4.6,Y_END-1.6,HE-8,HE+1,1.6),cyl(WX-4.6,Y_END-1.6,HE-8,HE+1,1.6))
body=U(orig,ext)
body=D(body,B(bx1-10.5,bx1-3.3,Y_CAV_END-0.01,Y_CAV_END+1.5,SEAT-2.6,SEAT+1.0),   # rebaje botones laterales
        *[B(cx-3.0,cx+3.0,19.0,Y0+1,1.0,3.8) for cx in (12.5,32.5,52.5)],   # 1 hueco por boton
        B(8.0,57.0,22.9,Y0+1,15.2,17.3))                                          # ranura de la tapa
body.export(OUT+'clawdpad_body.stl')
# ---------------- tapa ----------------
lid_poly=sbox(0,Y0+0.15,WX,Y_END).buffer(-R).buffer(R).union(sbox(0,Y0+0.15,WX,Y0+10))
lid=extrude_polygon(lid_poly,LID_T); lid.apply_translation([0,0,HE])
lid=U(lid,B(8.2,56.8,23.1,Y0+1,HE,HE+LID_T))
cx=(bx0+bx1)/2-0.85
win=sbox(cx-16.7,ycen-9.0,cx+16.7,ycen+9.0).buffer(-1).buffer(1)
lid=D(lid,extrude_polygon(win,5).apply_translation([0,0,HE-1]),
      cyl(4.6,Y_END-1.8,HE-1,HE+3,2.4),cyl(WX-4.6,Y_END-1.8,HE-1,HE+3,2.4))
lid.export(OUT+'clawdpad_lid.stl')
for n,m in (('body',body),('lid',lid)):
    print(n,m.is_watertight,m.bounds.round(1).tolist(),len(m.split(only_watertight=False)))
