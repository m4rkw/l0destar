# Run in FreeCAD (exec(open(...).read())) with the board STEP imported into doc "Board2" for the clearance check.
# Frame: STEP from kicad-cli (x = pcb x, y = -pcb y), board bottom z=0, top z=1.51.
import FreeCAD as App, Part, os
from FreeCAD import Vector as V
W = 2.4
ZB, ZF, ZT = -6.4, -4.0, 12.5      # base bottom, floor top, wall top / split plane
PCB_T = 1.51
HOLES = [(160.21,-82.63),(148.54,-95.71),(162.47,-99.31),(127.85,-82.56)]   # PCB M2 holes
STANDOFF_R, THRU_R, CBORE_R, CBORE_D = 2.75, 1.15, 2.25, 1.7   # base: screw from underneath
BOSS_R, TIP_R, TIP_H = 2.75, 2.5, 0.6                          # lid boss landing on the PCB
INSERT_R, INSERT_D = 1.6, 4.6                                  # M2 heat-set insert hole
def box(x0,x1,y0,y1,z0,z1): return Part.makeBox(x1-x0,y1-y0,z1-z0,V(x0,y0,z0))
def cyl(r,z0,z1,x,y): return Part.makeCylinder(r,z1-z0,V(x,y,z0))
BX0, BX1, BY0, BY1 = 108.37, 171.82, -103.0, -80.0   # PCB outline (Edge.Cuts 108.37,80 -> 171.82,103)
cav = [(BX0-2.47, 174.5, BY0-1.0, BY1+1.0)]          # J8 overhangs left to 106.92, J1 right to 173.38
def grow(r,d): return (r[0]-d,r[1]+d,r[2]-d,r[3]+d)
outer=inner=None
for r in cav:
    o=box(*grow(r,W),ZB,ZT); i=box(*r,ZF,ZT+1)
    outer=o if outer is None else outer.fuse(o); inner=i if inner is None else inner.fuse(i)
base=outer.cut(inner).removeSplitter()
for x,y in HOLES: base=base.fuse(cyl(STANDOFF_R,ZF-0.1,0.0,x,y))
for (x0,x1,y0,y1) in [(BX0,BX0+3,BY0,BY0+1.8),(BX1-3,BX1,BY0,BY0+1.8),(BX0,BX0+3,BY1-1.8,BY1),(BX1-3,BX1,BY1-1.8,BY1)]:
    base=base.fuse(box(x0,x1,y0,y1,ZF,0.0))
for x,y in HOLES:
    base=base.cut(cyl(THRU_R,ZB-1,0.1,x,y)).cut(cyl(CBORE_R,ZB-1,ZB+CBORE_D,x,y))
base=base.cut(box(102.0,106.5,-92.7,-81.7,-0.2,7.9))                 # J8 (2-pin, faces -X)
base=base.cut(box(151.79-8.0,151.79+8.0,-80.6,-76.4,-1.7,7.3))       # USB-C
base=base.cut(box(173.0,178.0,-96.7,-82.1,-0.5,11.2))                # J1 Micro-Fit (faces +X)
base=base.removeSplitter()
lid=None
for r in cav:
    o=box(*grow(r,W),ZT,ZT+2.4); lid=o if lid is None else lid.fuse(o)
lid=lid.removeSplitter()
for x,y in HOLES:
    lid=lid.fuse(cyl(TIP_R,PCB_T,PCB_T+TIP_H+0.01,x,y)).fuse(cyl(BOSS_R,PCB_T+TIP_H,ZT+0.01,x,y))
    lid=lid.cut(cyl(INSERT_R,PCB_T-1,PCB_T+INSERT_D,x,y)).cut(cyl(1.15,PCB_T+INSERT_D-0.01,PCB_T+INSERT_D+2.0,x,y))
lid=lid.removeSplitter()
if __name__ != "__main__" or True:
    doc=App.getDocument("Enclosure")
    for o in list(doc.Objects):
        if doc.getObject(o.Name) is not None and o.Name in ("Base","Lid"): doc.removeObject(o.Name)
    b=doc.addObject("Part::Feature","Base"); b.Shape=base
    l=doc.addObject("Part::Feature","Lid"); l.Shape=lid.translated(V(0,0,20))
    doc.recompute()
