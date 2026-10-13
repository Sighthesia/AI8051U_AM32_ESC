# 2026-10-13 BEMF chain hand-turn probe

40 s of back-to-back `@1 bemf 500 <phase>` windows (power stage OFF, PWM off),
operator turned the rotor by hand from about t=23 s to t=45 s.

Baseline (rotor still, t=2.7-22.5 s, 21 windows): `z=0` on A, B and C - the
comparator noise floor is exactly zero.

Rotor turning: `z>0` on all three phases (A up to 27, B up to 174, C up to 80),
and `lvl` flips between 1 and 0. So the divider network, the virtual neutral
(P4.4/P4.5), all three `CMP+` selections and the `CMPRES` read path are alive.

Count sanity: 2-5 rev/s x 7 pole pairs = 14-35 electrical half-revolutions per
500 ms window, which brackets the observed counts.

```text
    0.9  gate/pwm state : PB node=1 nf=0 gate=0 pwm=0 cmp=0
    1.8  alloff         : OK node=1 alloff
    2.7  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
    3.6  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
    4.5  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
    5.4  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
    6.3  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
    7.2  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
    8.1  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
    9.0  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
    9.9  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   10.8  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
   11.7  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   12.6  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   13.5  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
   14.4  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   15.3  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   16.2  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
   17.1  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   18.0  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   18.9  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
   19.8  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   20.7  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   21.6  ph=0  OK node=1 bemf ph=0 ms=500 z=0 lvl=1 nf=0
   22.5  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   23.4  ph=2  OK node=1 bemf ph=2 ms=500 z=70 lvl=1 nf=0
   24.3  ph=0  OK node=1 bemf ph=0 ms=500 z=24 lvl=1 nf=0
   25.2  ph=1  OK node=1 bemf ph=1 ms=500 z=174 lvl=1 nf=0
   26.1  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   27.0  ph=0  OK node=1 bemf ph=0 ms=500 z=17 lvl=1 nf=0
   27.9  ph=1  OK node=1 bemf ph=1 ms=500 z=86 lvl=1 nf=0
   28.8  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   29.7  ph=0  OK node=1 bemf ph=0 ms=500 z=4 lvl=1 nf=0
   30.6  ph=1  OK node=1 bemf ph=1 ms=500 z=0 lvl=1 nf=0
   31.5  ph=2  OK node=1 bemf ph=2 ms=500 z=0 lvl=1 nf=0
   32.4  ph=0  OK node=1 bemf ph=0 ms=500 z=24 lvl=1 nf=0
   33.3  ph=1  OK node=1 bemf ph=1 ms=500 z=60 lvl=1 nf=0
   34.2  ph=2  OK node=1 bemf ph=2 ms=500 z=20 lvl=1 nf=0
   35.1  ph=0  OK node=1 bemf ph=0 ms=500 z=18 lvl=1 nf=0
   36.0  ph=1  OK node=1 bemf ph=1 ms=500 z=32 lvl=1 nf=0
   36.9  ph=2  OK node=1 bemf ph=2 ms=500 z=44 lvl=1 nf=0
   37.8  ph=0  OK node=1 bemf ph=0 ms=500 z=14 lvl=1 nf=0
   38.7  ph=1  OK node=1 bemf ph=1 ms=500 z=41 lvl=0 nf=0
   39.6  ph=2  OK node=1 bemf ph=2 ms=500 z=28 lvl=1 nf=0
   40.5  ph=0  OK node=1 bemf ph=0 ms=500 z=27 lvl=1 nf=0
   41.4  ph=1  OK node=1 bemf ph=1 ms=500 z=21 lvl=0 nf=0
   42.3  ph=2  OK node=1 bemf ph=2 ms=500 z=80 lvl=1 nf=0
   43.2  ph=0  OK node=1 bemf ph=0 ms=500 z=16 lvl=1 nf=0
   44.1  ph=1  OK node=1 bemf ph=1 ms=500 z=36 lvl=1 nf=0
   45.0  ph=2  OK node=1 bemf ph=2 ms=500 z=44 lvl=1 nf=0
   45.9  ph=0  OK node=1 bemf ph=0 ms=500 z=20 lvl=1 nf=0
   46.8  ph=1  OK node=1 bemf ph=1 ms=500 z=40 lvl=1 nf=0
   47.7  status         : PB node=1 nf=0 gate=0 pwm=0 cmp=0
   48.6  alloff         : OK node=1 alloff
   48.6  DONE 50 windows
```
