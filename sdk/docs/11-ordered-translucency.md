# Translucent polygons in the hardware's order

Some 3D hardware of the late 1990s ordered translucent polygons by itself. The games written for it
submit them in whatever order they happen to come, and the hardware still blends them back to front.
The Dreamcast's and Naomi's PowerVR2 did this per pixel: in its auto-sort mode every pixel's
translucent fragments are blended far to near.

A port or emulator of such hardware has to restore that order before GL draws, because GL blends in
the order it is given. Pinedra's driver can do this for you, on its own thread and by a documented
rule. This chapter explains what the feature is for, why it lives in the driver, exactly what it does
and doesn't do, and how to use it. The normative definition is in the driver's specification
(§4.6, decisions D45 to D48); this chapter is the porter's view of it.

Available from driver 0.5.44. The current behaviour is driver 0.5.47's: the parts budget,
`GL_ORDER_PARTS_PND`, came with 0.5.47, and window-space corners far past the screen are drawn since
0.5.46.

## What it's for

GL has no notion of "translucent polygons in any order". If a program draws a far cloud layer after a
near character sprite, the cloud is blended over the character. On the original hardware the
character would stay in front. So every port of PowerVR2 games, and of any hardware that sorted
translucency itself, sorts its translucent list before drawing it.

Sorting by whole triangles is not enough. A long translucent triangle that spans a wide range of
depth (a beam, a sky, a trail) lies behind a flat sprite at one end and in front of it at the other.
Good ports therefore also **cut** such deep triangles at the depths of the flat ones around them, so
that each piece sorts correctly.

On a PC this costs nothing worth mentioning. On the MiSTer's ARM it does: a busy scene of 3,500
translucent triangles took a port's game thread about 5 ms a frame at 800 MHz, a third of a 60 Hz
frame, just to order and cut them.

## Why it's in the driver

- **It runs on the other core.** The driver's thread already takes the GL calls on the ARM's second
  core. With the feature on, the game's thread only records the draws, as it would anyway, and the
  driver's thread orders, cuts and packs the set while the game makes its next frame.
- **One rule for everyone.** The order is defined exactly (§4.6), deterministic and the same on
  every Pinedra. A port's PC build can sort by the same rule and get the same triangles. That makes
  differences between builds easy to find.
- **Aimed at the hardware's look.** The rule is tuned against per-pixel sorting, the PowerVR2's own
  behaviour.

## How to use it

### 1. Find the extension

```c
const char *ext = (const char *)glGetString(GL_EXTENSIONS);
int ordered = ext && strstr(ext, "GL_PND_ordered_translucency");
int window = ext && strstr(ext, "GL_PND_window_vertices");
```

The enumerants are in `pinedra.h`. The functions are the library's symbols. With `-lGL` they are
declared in `pinedra.h`; a program that loads `libGL.so.1` at run time gets them with
`pnd_gl_get_proc("glOrderKeyPointerPND")` and the like, or `dlsym`, using the typedefs in
`pinedra.h`. A PC driver has neither extension: keep your own sort for the PC build and use the
driver's where the extension string names it.

### 2. Draw opaque first, then the translucent list as one set

```c
draw_opaque_list();                        /* depth test and depth writes as the hardware had them */

if (ordered)
    glEnable(GL_ORDERED_TRANSLUCENCY_PND);
else
    sort_translucent_list_on_cpu();        /* your own code, for drivers without the extension */

for (each translucent polygon, in the game's submission order) {
    set_its_state();                       /* texture, blending, depth test, fog, ... */
    draw_it();                             /* arrays, immediate mode or display lists */
}

if (ordered)
    glDisable(GL_ORDERED_TRANSLUCENCY_PND);   /* the set is ordered and drawn now */
```

Every filled triangle drawn while the capability is on joins the set, with the state it was drawn
with: triangles, strips, fans, quads and polygons, from arrays, immediate mode or display lists.
Change texture, blending, depth state and so on between draws as you need. The driver remembers
each triangle's own state and draws it with that, even if you change a texture's contents later
in the frame. Points and lines are not ordered: they are drawn at once.

The set is drawn when the capability goes off. It is also drawn, as far as it has been collected,
by anything that needs the frame as it is: a read of the framebuffer (`glReadPixels`,
`glCopyTex(Sub)Image2D`, `glCopyPixels`), `glFinish`, the swap, binding another framebuffer object,
and a `glPopAttrib` that restores the capability to off. In those cases the capability stays on and
later triangles form a new set. A `glClear` does not end a set: the set is drawn after the clear.

### 3. Hand over the vertices as the hardware had them

PowerVR2-style hardware takes vertices already in screen coordinates. Give them to the driver as
they are:

```c
glEnable(GL_WINDOW_VERTICES_PND);
glWindowOriginPND(GL_UPPER_LEFT);          /* y counted down from the top row, as the hardware did */
/* each vertex: x and y in pixels, z the window depth (0 to 1), w = 1/w (the rhw) */
glVertexPointer(4, GL_FLOAT, stride, positions);
```

The 1/w of each vertex is then also its sort key. Chapter 9 ("Vertices in screen coordinates") has
the details and costs of window-space vertices. Ordering works with ordinary clip-space vertices
too. Then the driver uses each vertex's 1/w after the projection as the key.

### 4. Give your own keys only if you have them

The key of a vertex is a value that grows toward the viewer and is linear on the screen, as 1/w is.
The default, 1/w, is right for nearly everyone. A port that computes its own key per vertex can
hand it over:

```c
glOrderKeyPointerPND(GL_FLOAT, sizeof(float), keys);   /* one float per vertex */
glEnableClientState(GL_ORDER_KEY_ARRAY_PND);
/* or, in immediate mode, before each vertex: */
glOrderKeyfPND(key);
```

### 5. What to hand over

- **Every translucent triangle you want drawn**, in the game's submission order. When two triangles
  have the same order value, the driver keeps them in the order they came, as the hardware did.
- **After your own culling.** Cull back faces and degenerate triangles the way your hardware did,
  before you draw, or with GL's own state (`GL_CULL_FACE`, `glCullMinAreaPND`). The driver honours
  that state per triangle. It doesn't know any culling rule of your hardware beyond it.
- **Don't sort, cut or clip yourself.** The driver sorts, it cuts deep triangles, and it cuts
  window-space triangles whose corners lie far past the screen, even millions of pixels away, at its
  guard band, with perspective-correct colours and texture coordinates. Leave all of that to it.
- **Off-screen triangles are optional.** A triangle or part that lies wholly beyond one edge of the
  surface is not drawn. Handing such triangles over costs a little, dropping them yourself is fine.

## What the driver does

For each set, in this order:

1. **Keys and order values.** Each triangle's keys give it a range from its smallest to its largest
   key. Its order value is the middle of that range. A triangle with a key that is not between 0 and
   10^30 (or a NaN) gets the order value 0 and is drawn first.
2. **Shallow and deep.** A triangle whose largest key is at most 1.25 times its smallest is
   **shallow** (flat in depth: sprites, decals, most effects). One whose largest key is more than 1.05
   times its smallest is **deep** (it spans a range of depth). A triangle can be both. Shallow
   triangles at nearly the same depth, within 0.1 %, are joined into groups, each with the box of
   its members on the screen.
3. **Cuts.** Each deep triangle is cut at the depths of the shallow groups whose box meets its own
   box and whose depth lies inside its range. Each piece then sorts correctly against those groups.
   A triangle is cut only if it needs at most `GL_ORDER_CUTS_PND` cuts (32), and only while the
   set's parts stay within the budget (at least `GL_ORDER_PARTS_PND`, 1024 parts). A deep triangle
   that draws nothing (no area, or culled by its state) is not cut.
4. **Drawing.** The triangles and parts are drawn far to near by their order values, a stable sort:
   equal values keep the order they came in. Each is drawn with its own state. A triangle or part
   lying wholly beyond one edge of the surface is skipped; it still took part in steps 1 to 3.

```
   far  <------------------- key (1/w) ------------------->  near

   deep triangle   [============================================]
   flat sprite A                  |#####|
   flat sprite B                                  |#####|

   cut at A's and B's depths:
   parts           [=============][================][===========]
   drawn           part 1, A, part 2, B, part 3
```

## What the driver does not do

- **It does not sort per pixel.** It orders whole triangles and pieces of cut ones. Where that is not
  enough, a pixel's fragments can still come out of order:
  - triangles that **intersect** each other;
  - triangles that **overlap in a cycle** (A over B over C over A);
  - **two deep triangles** overlapping each other in depth, since deep triangles are cut only at the
    depths of shallow groups, never at each other's;
  - a deep triangle left **whole** because it needed more than `GL_ORDER_CUTS_PND` cuts or the parts
    budget was spent.
- **It knows only what you hand over.** Triangles you cull or drop before drawing don't take part in
  the order at all.
- **It does not cull by rules of its own** beyond GL's state (`GL_CULL_FACE` and its face,
  `glCullMinAreaPND`) and the off-screen test above.
- **It orders one set at a time.** Opaque geometry and earlier sets are not part of it. Draw the
  opaque list first, with depth writes, and the translucent set depth-tests against it as usual.

## Parameters

Set with `glOrderParameterfPND(pname, value)`, read with `glGetFloatv`. They are in no attribute
group and stay set until changed.

| Parameter | Default | Meaning | When to change it |
|---|---|---|---|
| `GL_ORDER_SHALLOW_PND` | 1.25 | a triangle is shallow when its largest key is at most this times its smallest | rarely |
| `GL_ORDER_DEEP_PND` | 1.05 | a triangle is deep when its largest key is more than this times its smallest | rarely |
| `GL_ORDER_CUTS_PND` | 32 | the most cuts a deep triangle may take; 0 turns cutting off | lower it if a few huge deep triangles cost too much |
| `GL_ORDER_PARTS_PND` | 1024 | the parts a set's cuts may make at least; the limit is the larger of this and n / 2 + 256 for a set of n triangles | raise it if large sets show deep triangles in the wrong place; lower it if the driver's thread is the limit and the pictures stay right |

## Costs

Measured on the MiSTer:

- **The game's thread** pays only for recording the draws, as for any draw.
- **The driver's thread** collects the triangles as they come and orders, cuts and packs them when
  the set ends. Measured at 800 MHz: about 2.8 µs per triangle in all. A frame of some 3,500
  translucent triangles, a few dozen of them deep, in 4 to 5 states takes about 9.8 ms. The same
  triangles drawn unordered take 4.4 ms from window-space vertices, 2.9 ms from clip coordinates.
- **Each part** made by cutting costs the driver's thread about 1.3 µs and the GPU about 0.6 µs (the
  ARM at 1 GHz).
- **State changes** cost the most. The sorted order mixes triangles of different draws, so every
  change of texture or state between neighbours in the order is a new draw for the GPU. Keep the
  translucent list's states few. A synthetic worst case, with a tenth of 4,000 triangles deep
  across 40 layers and some 2,500 state switches in the sorted order, takes about 33 ms.

`PND_STATS=60` prints, every 60 frames, the driver's time per frame and, from 0.5.47, the ordered
triangles and parts per frame. `PND_HUD=1` shows the CPU's and the GPU's time per frame on screen
(chapter 7).

## Checking your port

- If your project has a software renderer that sorts per pixel as the hardware did (emulators often
  do), compare its screenshots with the GPU's. That is the comparison the driver's rule was tuned
  with.
- Count with `PND_STATS`. A set whose parts reach the budget often is a candidate for a larger
  `GL_ORDER_PARTS_PND`. A frame that needs more than the GPU's 4,096 state snapshots is reported on
  standard error: fewer translucent states help.
- If a translucent effect looks wrong only with the driver's ordering, try `GL_ORDER_CUTS_PND` 0
  (no cutting) and a larger parts budget, to see whether cutting or the budget is involved. Then
  report it with a screenshot.
