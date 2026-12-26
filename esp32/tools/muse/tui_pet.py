BODY = """
................
..XX........XX..
.X..X......X..X.
.X...XXXXXX...X.
.X............X.
X..............X
X..............X
X..............X
X..............X
X..............X
X..............X
.X............X.
.X............X.
..XX........XX..
....XXXXXXXX....
................
""".strip().split("\n")
EGG = """
................
......XXXX......
.....X....X.....
....X......X....
...X........X...
...X........X...
..X..........X..
..X.X........X..
..XX.X..X.X..X..
..X...XX.X.X.X..
..X.........XX..
..X..........X..
...X........X...
....X......X....
.....XXXXXX.....
................
""".strip().split("\n")
def mk(marks, base=BODY):
    g=[list(r) for r in base]
    for (x,y) in marks: g[y][x]='X'
    return ["".join(r) for r in g]
def rect(x0,y0,x1,y1): return [(x,y) for x in range(x0,x1+1) for y in range(y0,y1+1)]
def box(x0,y0,x1,y1): return [(x,y) for x in range(x0,x1+1) for y in range(y0,y1+1) if x in(x0,x1) or y in (y0,y1)]
eyes_open = rect(3,6,4,7)+rect(11,6,12,7)
eyes_shut = rect(3,7,4,7)+rect(11,7,12,7)
eyes_big = box(3,5,5,7)+box(10,5,12,7)
eyes_up_r = rect(4,5,5,6)+rect(12,5,13,6)
eyes_up_l = rect(2,5,3,6)+rect(10,5,11,6)
eyes_x = [(3,5),(5,5),(4,6),(3,7),(5,7),(10,5),(12,5),(11,6),(10,7),(12,7)]
eyes_happy = [(3,7),(4,6),(5,7),(10,7),(11,6),(12,7)]
m_smile = [(6,9),(7,10),(8,10),(9,9)]
m_o = box(7,9,8,10)
m_flat = rect(6,10,9,10)
m_open = box(6,9,9,11)
m_frown = [(6,10),(7,9),(8,9),(9,10)]
frames = {
 "IDLE": mk(eyes_open+m_smile), "BLINK": mk(eyes_shut+m_smile),
 "LISTEN_A": mk(eyes_big+m_o), "LISTEN_B": mk(eyes_big+m_flat),
 "THINK_A": mk(eyes_up_r+m_flat), "THINK_B": mk(eyes_up_l+m_flat),
 "SPEAK_A": mk(eyes_open+m_open), "SPEAK_B": mk(eyes_open+m_flat),
 "ERROR": mk(eyes_x+m_frown), "BYE": mk(eyes_shut+m_flat), "HAPPY": mk(eyes_happy+m_open),
 "EGG": EGG,
}
import sys
out=[]
for n,f in frames.items():
    print(n); print("\n".join(r.replace('.',' ').replace('X','#') for r in f))
    vals=[int(r.replace('.','0').replace('X','1'),2) for r in f]
    out.append("    [PET_%s] = { %s },"%(n, ", ".join("0x%04x"%v for v in vals)))

print("\n".join(out))
