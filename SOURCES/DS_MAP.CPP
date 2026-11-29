#include "DS_MAP.H"

#include "C_EXTERN.H"
#include "CONTROL.H"
#include "GRILLE.H"

#include <SYSTEM/DS_LINK.H>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The picture: 4 pixels a brick (512 world units). An interior is one grid of
   64 bricks a side; outdoors the island squares around the current one are
   drawn too, 3 x 3 of them, so walking into the next one does not jump. */
#define CUBE_CELLS 64
#define GRID_MAX (CUBE_CELLS * 3)
#define MAP_PX 4
#define MAP_MAX (GRID_MAX * MAP_PX)
#define MAP_UNITS_PER_PX (SIZE_BRICK_XZ / MAP_PX)
#define CUBE_UNITS (CUBE_CELLS * SIZE_BRICK_XZ)

/* The brick block header, as GRILLE.CPP skips it. */
#define DS_HEADER_BLOCK 3

/* How many bricks above the hero's feet an interior is still drawn: enough for
   the walls of the room he is in, not the floor above it. */
#define SLICE_ABOVE 6
/* An interior is redrawn when the hero has stood this many bricks off the floor
   it was drawn for, for this many polls (a jump is not a new floor). */
#define FLOOR_STEP 2
#define FLOOR_POLLS 30

/* The grid now drawn: its side in bricks, and the world position of its first
   brick (outdoors the current square is the middle one, so this is negative). */
static S32 s_cells = CUBE_CELLS;
static S32 s_size = CUBE_CELLS * MAP_PX;
static S32 s_originX = 0, s_originZ = 0;

/* The whole grid as drawn, and what is published: only the bricks the hero
   has seen. */
static U32 s_full[MAP_MAX * MAP_MAX];
static U32 s_map[MAP_MAX * MAP_MAX];
static S32 s_gen = 0;

/* World height of each brick's top as drawn; NO_CELL where nothing is. */
#define NO_CELL (-0x7FFFFFFF)
static S32 s_cellY[GRID_MAX][GRID_MAX];

/* What the player has seen, a bit a brick, by interior scene or by island
   square, so the map does not show what the top screen has not. It belongs
   to the game being played: a saved game keeps it in a file beside its own,
   a new game starts with none. */
#define SEEN_BYTES (CUBE_CELLS * CUBE_CELLS / 8)
#define SEEN_SUFFIX ".map"
#define SEEN_MAGIC 0x324D5344u /* "DSM2" */
#define SEEN_MAX 2048
/* Outdoor keys: an island square, apart from interior scene numbers. */
#define SEEN_OUTDOORS 0x10000
/* How often (in polls) the view is checked for new ground. */
#define SEEN_POLLS 6
/* Ground is only marked seen this many bricks round the hero, indoors and
   out, so the map opens as he goes rather than a whole screen at once. */
#define SEEN_RANGE 12
typedef struct {
    S32 key;
    U8 bits[SEEN_BYTES];
} T_SEEN;
static T_SEEN *s_seenList[SEEN_MAX];
static S32 s_seenCount = 0;
static S32 s_seenPolls = 0;
/* The seen bits of each 64-brick block of the grid; NULL where there is no
   ground or no room left to remember it (then it is shown whole). */
static U8 *s_block[3][3];
static S32 s_blockHas[3][3];

/* What the picture shows now. */
static S32 s_haveKey = 0;
static S32 s_keyMode, s_keyIsland, s_keyCube, s_keyLevel, s_keyCubeX, s_keyCubeY;
static const void *s_keyData;
static S32 s_offFloorPolls = 0;
static S32 s_bounds[4] = {0, 0, CUBE_CELLS - 1, CUBE_CELLS - 1};

/* Screen axes in world terms, kept from the last poll they could be read. */
static S32 s_right[2] = {1024, 0};
static S32 s_up[2] = {0, -1024};

static inline U32 Rgb(S32 r, S32 g, S32 b) {
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return 0xFF000000u | ((U32)r << 16) | ((U32)g << 8) | (U32)b;
}

static inline U32 Mix(U32 under, U32 over, S32 over256) {
    if ((under >> 24) == 0)
        return (over & 0x00FFFFFFu) | ((U32)(0xFF * over256 / 256) << 24);
    S32 u = 256 - over256;
    S32 r = (S32)((under >> 16) & 255) * u + (S32)((over >> 16) & 255) * over256;
    S32 g = (S32)((under >> 8) & 255) * u + (S32)((over >> 8) & 255) * over256;
    S32 b = (S32)(under & 255) * u + (S32)(over & 255) * over256;
    return Rgb(r >> 8, g >> 8, b >> 8);
}

static void FillCell(S32 cx, S32 cz, U32 c) {
    for (S32 y = 0; y < MAP_PX; y++)
        for (S32 x = 0; x < MAP_PX; x++)
            s_full[(cz * MAP_PX + y) * s_size + cx * MAP_PX + x] = c;
}

/* Fills picture pixels (u0..u1, v0..v1), clipped, with a frame `edge` round a
   `fill` (blended `fillMix` / 256 over what is there when under 256). */
static void FillRect(S32 u0, S32 v0, S32 u1, S32 v1, U32 edge, U32 fill, S32 fillMix);

/* ---------------------------------------------------------------- interior */

/* Collision of brick (x, y, z) of the grid; 0 is open. As WorldColBrick. */
static U8 BrickCol(S32 x, S32 y, S32 z) {
    const U8 *p = BufCube + x * 50 + y * 2 + z * 3200;
    if (p[0] == 0)
        return p[1];
    const U8 *adr = GetAdrBlock(p[0] - 1);
    return adr[DS_HEADER_BLOCK + p[1] * 4];
}

/* Height of column (x, z) in bricks (the top of its highest solid brick below
   `top`), or 0 when it has none. */
static S32 ColumnTop(S32 x, S32 z, S32 top) {
    for (S32 y = top - 1; y >= 0; y--) {
        if (BrickCol(x, y, z) != 0)
            return y + 1;
    }
    return 0;
}

static void DrawInterior(S32 level) {
    static S32 h[CUBE_CELLS][CUBE_CELLS];
    S32 top = level + SLICE_ABOVE;
    if (top > SIZE_CUBE_Y)
        top = SIZE_CUBE_Y;
    if (top < 1)
        top = 1;

    S32 x0 = CUBE_CELLS, z0 = CUBE_CELLS, x1 = -1, z1 = -1;
    for (S32 z = 0; z < CUBE_CELLS; z++) {
        for (S32 x = 0; x < CUBE_CELLS; x++) {
            h[z][x] = ColumnTop(x, z, top);
            s_cellY[z][x] = h[z][x] > 0 ? h[z][x] * SIZE_BRICK_Y : NO_CELL;
            if (h[z][x] > 0) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (z < z0) z0 = z;
                if (z > z1) z1 = z;
            }
        }
    }

    for (S32 z = 0; z < CUBE_CELLS; z++) {
        for (S32 x = 0; x < CUBE_CELLS; x++) {
            const S32 v = h[z][x];
            if (v == 0) {
                FillCell(x, z, 0);
                continue;
            }
            /* Below the hero's floor dark, his floor steel, walls pale; a
               little lighter each brick up within each. */
            U32 c;
            if (v <= level - FLOOR_STEP)
                c = Rgb(24 + v * 3, 34 + v * 4, 48 + v * 4);
            else if (v < level + FLOOR_STEP)
                c = Rgb(58 + (v - level) * 8, 84 + (v - level) * 10, 104 + (v - level) * 10);
            else
                c = Rgb(150 + v * 3, 190 + v * 2, 200 + v * 2);
            FillCell(x, z, c);

            /* Edges: the frame's cyan where the scene ends, a dark line where
               the floor drops or rises. */
            static const S32 dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
            for (S32 side = 0; side < 4; side++) {
                const S32 nx = x + dx[side], nz = z + dz[side];
                const S32 n = (nx < 0 || nz < 0 || nx >= CUBE_CELLS || nz >= CUBE_CELLS) ? 0 : h[nz][nx];
                U32 edge;
                if (n == 0)
                    edge = Rgb(0x84, 0xC8, 0xC8);
                else if (n < v - 1)
                    edge = Rgb(10, 14, 20);
                else
                    continue;
                for (S32 i = 0; i < MAP_PX; i++) {
                    const S32 px = side == 0 ? 0 : side == 1 ? MAP_PX - 1 : i;
                    const S32 pz = side == 2 ? 0 : side == 3 ? MAP_PX - 1 : i;
                    s_full[(z * MAP_PX + pz) * s_size + x * MAP_PX + px] = edge;
                }
            }
        }
    }

    if (x1 < 0) {
        x0 = z0 = 0;
        x1 = z1 = CUBE_CELLS - 1;
    }
    s_bounds[0] = x0;
    s_bounds[1] = z0;
    s_bounds[2] = x1;
    s_bounds[3] = z1;
}

/* ---------------------------------------------------------------- exterior */

/* The colour a ground half shows in the game: its texture's tone inside the
   triangle, or its flat colour, from the normal palette; 0 when it has none. */
static U32 HalfColour(const T_HALF_POLY *half) {
    const U8 *pal = PtrPalNormal ? PtrPalNormal : PtrPal;
    if (pal == NULL)
        return 0;
    if (half->TexFlag && ListTexDef != NULL && GroundTexture != NULL) {
        /* The middle of the triangle and half way from it to each corner, so a
           patterned texture (cobbles) gives its overall tone, not one stone. */
        const T_HALF_TEX *t = &ListTexDef[half->IndexTex];
        const S32 mu = ((S32)t->Tx0 + t->Tx1 + t->Tx2) / 3, mv = ((S32)t->Ty0 + t->Ty1 + t->Ty2) / 3;
        const S32 su[4] = {mu, (mu + t->Tx0) / 2, (mu + t->Tx1) / 2, (mu + t->Tx2) / 2};
        const S32 sv[4] = {mv, (mv + t->Ty0) / 2, (mv + t->Ty1) / 2, (mv + t->Ty2) / 2};
        S32 r = 0, g = 0, b = 0;
        for (S32 i = 0; i < 4; i++) {
            const S32 c = GroundTexture[((sv[i] >> 8) & 255) * 256 + ((su[i] >> 8) & 255)];
            r += pal[c * 3];
            g += pal[c * 3 + 1];
            b += pal[c * 3 + 2];
        }
        return Rgb(r / 4, g / 4, b / 4);
    }
    if (half->PolyFlag) {
        const S32 c = (half->Bank << 4) + 11;
        return Rgb(pal[c * 3], pal[c * 3 + 1], pal[c * 3 + 2]);
    }
    return 0;
}

static U32 GroundColour(const T_HALF_POLY *half, S32 height, S32 hmin, S32 hmax, S32 light, S32 depth) {
    const S32 cj = half->CodeJeu;
    switch (cj) {
    case CJ_WATER:
    case CJ_ANIMATED_WATER:
        return Rgb(24, 58 - depth, 118 - depth * 3);
    case CJ_FOOT_WATER:
        return Rgb(52, 104, 150);
    case CJ_LAVE:
    case CJ_ANIMATED_LAVE:
        return Rgb(196, 70, 24);
    case CJ_GAZ:
    case CJ_ANIMATED_GAZ:
        return Rgb(130, 140, 40);
    default:
        break;
    }
    const S32 k = 150 + light * 7; /* 150..255 */
    const U32 game = HalfColour(half);
    if (game != 0) {
        const S32 r = (game >> 16) & 255, g = (game >> 8) & 255, b = game & 255;
        return Rgb(r * k >> 8, g * k >> 8, b * k >> 8);
    }
    const S32 t = hmax > hmin ? (height - hmin) * 256 / (hmax - hmin) : 0;
    const S32 r = 60 + (110 * t >> 8), g = 104 + (40 * t >> 8), b = 50 + (44 * t >> 8);
    return Rgb(r * k >> 8, g * k >> 8, b * k >> 8);
}

/* Draws the island square whose data LoadCube last set up, as grid block
   (bx, bz). */
static void DrawSquare(S32 bx, S32 bz) {
    S32 hmin = 0x7FFF, hmax = -0x7FFF;
    for (S32 i = 0; i < 65 * 65; i++) {
        if (MapSommetY[i] < hmin) hmin = MapSommetY[i];
        if (MapSommetY[i] > hmax) hmax = MapSommetY[i];
    }

    const S32 cx0 = bx * CUBE_CELLS, cz0 = bz * CUBE_CELLS;
    for (S32 dz = 0; dz < CUBE_CELLS; dz++) {
        for (S32 dx = 0; dx < CUBE_CELLS; dx++) {
            const T_HALF_POLY *poly = &MapPolyGround[dz * 64 * 2 + dx * 2];
            const S32 i0 = dz * 65 + dx;
            const S32 height = (MapSommetY[i0] + MapSommetY[i0 + 1] + MapSommetY[i0 + 65] + MapSommetY[i0 + 66]) / 4;
            const S32 light = MapIntensity[i0] & 15;
            const S32 depth = MapIntensity[i0] >> 4;
            s_cellY[cz0 + dz][cx0 + dx] = height;
            for (S32 py = 0; py < MAP_PX; py++) {
                for (S32 px = 0; px < MAP_PX; px++) {
                    /* Which half of the square this pixel is in, as CalculAltitudeObjet. */
                    const S32 x = px * MAP_UNITS_PER_PX + MAP_UNITS_PER_PX / 2;
                    const S32 z = py * MAP_UNITS_PER_PX + MAP_UNITS_PER_PX / 2;
                    const S32 right = poly->Sens == 0 ? (x >= z) : (511 - x <= z);
                    s_full[((cz0 + dz) * MAP_PX + py) * s_size + (cx0 + dx) * MAP_PX + px] =
                        GroundColour(&poly[right], height, hmin, hmax, light, depth);
                }
            }
        }
    }

    /* Houses, trees, rocks: their footprints. */
    const S32 u0 = cx0 * MAP_PX, v0 = cz0 * MAP_PX;
    for (S32 n = 0; ListDecors != NULL && n < NbObjDecors; n++) {
        const T_DECORS *d = &ListDecors[n];
        if (d->Body & DEC_INVISIBLE)
            continue;
        if (d->XMax - d->XMin > 8192 || d->ZMax - d->ZMin > 8192)
            continue;
        FillRect(u0 + d->XMin / MAP_UNITS_PER_PX, v0 + d->ZMin / MAP_UNITS_PER_PX, u0 + d->XMax / MAP_UNITS_PER_PX,
                 v0 + d->ZMax / MAP_UNITS_PER_PX, Rgb(36, 30, 26), Rgb(112, 98, 84), 256);
    }
}

static void ClearBlock(S32 bx, S32 bz) {
    for (S32 dz = 0; dz < CUBE_CELLS; dz++) {
        for (S32 dx = 0; dx < CUBE_CELLS; dx++) {
            s_cellY[bz * CUBE_CELLS + dz][bx * CUBE_CELLS + dx] = NO_CELL;
            FillCell(bx * CUBE_CELLS + dx, bz * CUBE_CELLS + dz, 0);
        }
    }
}

/* Whether the island map has a square at (x, y) of its 16 x 16. */
static S32 SquareExists(S32 x, S32 y) {
    return IsleMapIndex != NULL && x >= 0 && y >= 0 && x < 16 && y < 16 && (IsleMapIndex[y * 16 + x] & 127) != 0;
}

/* The current square in the middle and its neighbours round it, each loaded
   the way the terrain renderer loads them for the horizon, with the current
   one loaded back last. A phantom square (the sea past the edge) is not on
   the island map and has no neighbours to show. */
static void DrawExterior(void) {
    const S32 here = SquareExists(CurrentCubeX, CurrentCubeY);
    for (S32 bz = 0; bz < 3; bz++) {
        for (S32 bx = 0; bx < 3; bx++) {
            s_blockHas[bz][bx] = 0;
            if (bx == 1 && bz == 1)
                continue;
            ClearBlock(bx, bz);
            const S32 x = CurrentCubeX + bx - 1, y = CurrentCubeY + bz - 1;
            if (here && SquareExists(x, y) && LoadCube(x, y)) {
                DrawSquare(bx, bz);
                s_blockHas[bz][bx] = 1;
            }
        }
    }
    if (here)
        LoadCube(CurrentCubeX, CurrentCubeY);
    DrawSquare(1, 1);
    s_blockHas[1][1] = 1;

    s_bounds[0] = s_bounds[1] = -CUBE_CELLS;
    s_bounds[2] = s_bounds[3] = 2 * CUBE_CELLS - 1;
}

/* ------------------------------------------------------------------ common */

static void FillRect(S32 u0, S32 v0, S32 u1, S32 v1, U32 edge, U32 fill, S32 fillMix) {
    if (u0 > u1) {
        S32 t = u0;
        u0 = u1;
        u1 = t;
    }
    if (v0 > v1) {
        S32 t = v0;
        v0 = v1;
        v1 = t;
    }
    if (u1 < 0 || v1 < 0 || u0 >= s_size || v0 >= s_size)
        return;
    const S32 cu0 = u0 < 0 ? 0 : u0, cv0 = v0 < 0 ? 0 : v0;
    const S32 cu1 = u1 >= s_size ? s_size - 1 : u1, cv1 = v1 >= s_size ? s_size - 1 : v1;
    for (S32 v = cv0; v <= cv1; v++) {
        for (S32 u = cu0; u <= cu1; u++) {
            U32 *p = &s_full[v * s_size + u];
            const S32 isEdge = u == u0 || u == u1 || v == v0 || v == v1;
            *p = isEdge ? edge : fillMix >= 256 ? fill : Mix(*p, fill, fillMix);
        }
    }
}

/* The ways out of the scene (change-cube zones), in the game's gold. */
static void DrawExits(void) {
    const U32 gold = Rgb(0xFA, 0xDC, 0x78);
    for (S32 n = 0; ListZone != NULL && n < NbZones; n++) {
        const T_ZONE *zn = &ListZone[n];
        if (zn->Type != 0)
            continue;
        /* Outdoors the island squares are walked across through zones on their
           edges; those are not ways out to show, only the doors are. */
        const S32 x0 = zn->X0 < zn->X1 ? zn->X0 : zn->X1, x1 = zn->X0 < zn->X1 ? zn->X1 : zn->X0;
        const S32 z0 = zn->Z0 < zn->Z1 ? zn->Z0 : zn->Z1, z1 = zn->Z0 < zn->Z1 ? zn->Z1 : zn->Z0;
        if (CubeMode != 0 && (x0 <= 0 || z0 <= 0 || x1 >= CUBE_UNITS - 1 || z1 >= CUBE_UNITS - 1))
            continue;
        FillRect((zn->X0 - s_originX) / MAP_UNITS_PER_PX, (zn->Z0 - s_originZ) / MAP_UNITS_PER_PX,
                 (zn->X1 - s_originX) / MAP_UNITS_PER_PX, (zn->Z1 - s_originZ) / MAP_UNITS_PER_PX, gold, gold, 110);
    }
}

/* Where world point (x, y, z) lands on the screen, through whichever
   projection the scene was drawn with. */
static S32 ScreenOf(S32 x, S32 y, S32 z, S32 *sx, S32 *sy) {
    if (TypeProj == TYPE_ISO) {
        LongProjectPoint(x, y, z);
    } else {
        LongWorldRotatePoint(x, y, z);
        if (!LongProjectPoint(X0, Y0, Z0))
            return 0;
    }
    *sx = Xp;
    *sy = Yp;
    return 1;
}

static void Normalise(S32 *v, double x, double z) {
    const double len = sqrt(x * x + z * z);
    if (len < 1e-6)
        return;
    v[0] = (S32)floor(x * 1024.0 / len + 0.5);
    v[1] = (S32)floor(z * 1024.0 / len + 0.5);
}

/* Screen steps of world +x (a, b) and +z (c, d) around the hero, `step` units
   long; false when a point does not land on the screen. */
static S32 ScreenSteps(const T_OBJET *hero, S32 step, double *a, double *b, double *c, double *d) {
    S32 ax, ay, bx, by, cx, cy;
    const S32 x = hero->Obj.X, y = hero->Obj.Y, z = hero->Obj.Z;
    if (!ScreenOf(x, y, z, &ax, &ay) || !ScreenOf(x + step, y, z, &bx, &by) || !ScreenOf(x, y, z + step, &cx, &cy))
        return 0;
    *a = bx - ax;
    *b = by - ay;
    *c = cx - ax;
    *d = cy - ay;
    return fabs(*a * *d - *b * *c) > 1.0;
}

/* Which world directions the top screen's right and up are, around the hero.
   Only the camera's turn is kept: up is the ground direction that goes straight
   up the screen, right is square to it on the side the screen puts right. A
   map sheared to follow the perspective would wobble as the camera moves. */
static void ReadView(const T_OBJET *hero) {
    const S32 keep[5] = {X0, Y0, Z0, Xp, Yp};
    double a, b, c, d;
    /* Long steps so the screen's whole pixels do not jitter the angle; shorter
       ones when the long ones leave the view. */
    S32 ok = ScreenSteps(hero, 4096, &a, &b, &c, &d) || ScreenSteps(hero, 1024, &a, &b, &c, &d);
    X0 = keep[0];
    Y0 = keep[1];
    Z0 = keep[2];
    Xp = keep[3];
    Yp = keep[4];
    if (!ok)
        return;
    /* Up: the ground direction with no sideways step, pointing up the screen. */
    double ux = c, uz = -a;
    if (b * ux + d * uz > 0) {
        ux = -ux;
        uz = -uz;
    }
    /* Right: square to up, on the side that steps right on the screen. */
    double rx = uz, rz = -ux;
    if (a * rx + c * rz < 0) {
        rx = -rx;
        rz = -rz;
    }
    Normalise(s_up, ux, uz);
    Normalise(s_right, rx, rz);
}

static void Redraw(S32 level) {
    if (CubeMode == 0) {
        s_cells = CUBE_CELLS;
        s_originX = s_originZ = 0;
    } else {
        s_cells = GRID_MAX;
        s_originX = s_originZ = -CUBE_UNITS;
    }
    s_size = s_cells * MAP_PX;
    if (CubeMode == 0)
        DrawInterior(level);
    else
        DrawExterior();
    DrawExits();
}

/* ---------------------------------------------------------------- seen */

/* The file beside saved game `savePath` that holds what its player has seen. */
static S32 SeenPath(char *out, size_t max, const char *savePath) {
    if (savePath == NULL || savePath[0] == 0 || strlen(savePath) + sizeof(SEEN_SUFFIX) > max)
        return 0;
    strcpy(out, savePath);
    strcat(out, SEEN_SUFFIX);
    return 1;
}

static U8 *SeenBits(S32 key) {
    for (S32 i = 0; i < s_seenCount; i++)
        if (s_seenList[i]->key == key)
            return s_seenList[i]->bits;
    if (s_seenCount >= SEEN_MAX)
        return NULL;
    T_SEEN *e = (T_SEEN *)calloc(1, sizeof(T_SEEN));
    if (e == NULL)
        return NULL;
    e->key = key;
    s_seenList[s_seenCount++] = e;
    return e->bits;
}

/* Which seen bits each block of the grid uses. */
static void BindBlocks(void) {
    for (S32 bz = 0; bz < 3; bz++)
        for (S32 bx = 0; bx < 3; bx++)
            s_block[bz][bx] = NULL;
    if (CubeMode == 0) {
        s_block[0][0] = NumCube >= 0 ? SeenBits(NumCube) : NULL;
        return;
    }
    for (S32 bz = 0; bz < 3; bz++) {
        for (S32 bx = 0; bx < 3; bx++) {
            const S32 x = CurrentCubeX + bx - 1, y = CurrentCubeY + bz - 1;
            if (s_blockHas[bz][bx] && x >= 0 && y >= 0 && x < 16 && y < 16)
                s_block[bz][bx] = SeenBits(SEEN_OUTDOORS + (Island & 255) * 256 + y * 16 + x);
        }
    }
}

void DsMap_NewGame(void) {
    for (S32 i = 0; i < s_seenCount; i++)
        free(s_seenList[i]);
    s_seenCount = 0;
    s_haveKey = 0;
}

static U32 ReadU32(const U8 *b) { return (U32)b[0] | (U32)b[1] << 8 | (U32)b[2] << 16 | (U32)b[3] << 24; }

static void WriteU32(U8 *b, U32 v) {
    b[0] = (U8)v;
    b[1] = (U8)(v >> 8);
    b[2] = (U8)(v >> 16);
    b[3] = (U8)(v >> 24);
}

void DsMap_LoadFor(const char *savePath) {
    DsMap_NewGame();
    char path[ADELINE_MAX_PATH + 8];
    if (!SeenPath(path, sizeof(path), savePath))
        return;
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return;
    U8 head[8];
    if (fread(head, 1, 8, f) == 8 && ReadU32(head) == SEEN_MAGIC) {
        const U32 count = ReadU32(head + 4);
        for (U32 i = 0; i < count && i < SEEN_MAX; i++) {
            U8 key[4];
            U8 bits[SEEN_BYTES];
            if (fread(key, 1, 4, f) != 4 || fread(bits, 1, SEEN_BYTES, f) != SEEN_BYTES)
                break;
            U8 *to = SeenBits((S32)ReadU32(key));
            if (to != NULL)
                memcpy(to, bits, SEEN_BYTES);
        }
    }
    fclose(f);
}

void DsMap_SaveFor(const char *savePath) {
    /* Without the panel nothing has been marked: leave any file there alone. */
    if (!DsLink_IsActive())
        return;
    char path[ADELINE_MAX_PATH + 8];
    if (!SeenPath(path, sizeof(path), savePath))
        return;
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return;
    U8 head[8];
    WriteU32(head, SEEN_MAGIC);
    WriteU32(head + 4, (U32)s_seenCount);
    fwrite(head, 1, 8, f);
    for (S32 i = 0; i < s_seenCount; i++) {
        U8 key[4];
        WriteU32(key, (U32)s_seenList[i]->key);
        fwrite(key, 1, 4, f);
        fwrite(s_seenList[i]->bits, 1, SEEN_BYTES, f);
    }
    fclose(f);
}

/* Whether grid brick (x, z) has been seen; a block nobody keeps is shown. */
static S32 IsSeen(S32 x, S32 z) {
    if (x < 0 || z < 0 || x >= s_cells || z >= s_cells)
        return 0;
    const U8 *bits = s_block[z / CUBE_CELLS][x / CUBE_CELLS];
    if (bits == NULL)
        return 1;
    const S32 bit = (z % CUBE_CELLS) * CUBE_CELLS + x % CUBE_CELLS;
    return bits[bit >> 3] >> (bit & 7) & 1;
}

/* Marks the bricks whose ground lands on the top screen now, and the hero's
   own surroundings. Returns how many were new. */
static S32 SeeView(const T_OBJET *hero) {
    const S32 keep[5] = {X0, Y0, Z0, Xp, Yp};
    const S32 hx = (hero->Obj.X - s_originX) / SIZE_BRICK_XZ, hz = (hero->Obj.Z - s_originZ) / SIZE_BRICK_XZ;
    S32 fresh = 0;
    for (S32 z = 0; z < s_cells; z++) {
        for (S32 x = 0; x < s_cells; x++) {
            U8 *bits = s_block[z / CUBE_CELLS][x / CUBE_CELLS];
            if (bits == NULL || s_cellY[z][x] == NO_CELL)
                continue;
            const S32 bit = (z % CUBE_CELLS) * CUBE_CELLS + x % CUBE_CELLS;
            if (bits[bit >> 3] >> (bit & 7) & 1)
                continue;
            S32 in = abs(x - hx) <= 2 && abs(z - hz) <= 2;
            if (!in && (x - hx) * (x - hx) + (z - hz) * (z - hz) <= SEEN_RANGE * SEEN_RANGE) {
                S32 sx, sy;
                in = ScreenOf(s_originX + x * SIZE_BRICK_XZ + SIZE_BRICK_XZ / 2, s_cellY[z][x],
                              s_originZ + z * SIZE_BRICK_XZ + SIZE_BRICK_XZ / 2, &sx, &sy) &&
                     sx >= 0 && sy >= 0 && sx < (S32)ModeDesiredX && sy < (S32)ModeDesiredY;
            }
            if (in) {
                bits[bit >> 3] |= (U8)(1 << (bit & 7));
                fresh++;
            }
        }
    }
    X0 = keep[0];
    Y0 = keep[1];
    Z0 = keep[2];
    Xp = keep[3];
    Yp = keep[4];
    return fresh;
}

/* Publishes the drawn grid with what has not been seen left clear. */
static void Publish(void) {
    for (S32 z = 0; z < s_cells; z++) {
        for (S32 x = 0; x < s_cells; x++) {
            const S32 show = IsSeen(x, z);
            for (S32 y = 0; y < MAP_PX; y++) {
                const S32 at = (z * MAP_PX + y) * s_size + x * MAP_PX;
                if (show)
                    memcpy(s_map + at, s_full + at, sizeof(U32) * MAP_PX);
                else
                    memset(s_map + at, 0, sizeof(U32) * MAP_PX);
            }
        }
    }
    DsLink_PublishAsset(DS_ASSET_MAP, s_map, s_size, s_size);
    s_gen++;
    if (s_gen <= 0)
        s_gen = 1;
}

S32 DsMap_Update(S32 *st, S32 live) {
    S32 *out = st + DS_MAP_FIRST;
    memset(out, 0, sizeof(S32) * DS_MAP_SLOTS);
    out[0] = s_gen;

    const S32 have = live && Control_HasLiveScene() &&
                     (CubeMode == 0 ? BufCube != NULL : (MapPolyGround != NULL && MapSommetY != NULL && MapIntensity != NULL));
    if (!have)
        return 17;

    const T_OBJET *hero = &ListObjet[NUM_PERSO];
    S32 level = 0;
    if (CubeMode == 0) {
        level = hero->Obj.Y >> 8;
        if (level < 0) level = 0;
        if (level > SIZE_CUBE_Y) level = SIZE_CUBE_Y;
    }

    const void *data = CubeMode == 0 ? (const void *)BufCube : (const void *)MapPolyGround;
    const S32 sameScene = s_haveKey && s_keyMode == CubeMode && s_keyIsland == Island && s_keyCube == NumCube &&
                          s_keyData == data &&
                          (CubeMode == 0 || (s_keyCubeX == CurrentCubeX && s_keyCubeY == CurrentCubeY));
    S32 redraw = !sameScene;
    if (sameScene && CubeMode == 0) {
        const S32 off = level - s_keyLevel;
        if (off >= FLOOR_STEP || off <= -FLOOR_STEP)
            redraw = ++s_offFloorPolls >= FLOOR_POLLS;
        else
            s_offFloorPolls = 0;
    }
    if (redraw) {
        s_haveKey = 1;
        s_keyMode = CubeMode;
        s_keyIsland = Island;
        s_keyCube = NumCube;
        s_keyData = data;
        s_keyLevel = level;
        s_keyCubeX = CurrentCubeX;
        s_keyCubeY = CurrentCubeY;
        s_offFloorPolls = 0;
        Redraw(level);
        BindBlocks();
        SeeView(hero);
        Publish();
        s_seenPolls = 0;
    } else if (++s_seenPolls >= SEEN_POLLS) {
        s_seenPolls = 0;
        if (SeeView(hero))
            Publish();
    }
    out[0] = s_gen;

    ReadView(hero);

    const S32 keepX = X0, keepZ = Z0;
    LongRotate(0, 1024, hero->Obj.Beta);
    const S32 fx = X0, fz = Z0;
    X0 = keepX;
    Z0 = keepZ;

    out[1] = 1;
    out[2] = hero->Obj.X;
    out[3] = hero->Obj.Z;
    out[4] = fx;
    out[5] = fz;
    out[6] = s_right[0];
    out[7] = s_right[1];
    out[8] = s_up[0];
    out[9] = s_up[1];
    for (S32 i = 0; i < 4; i++)
        out[10 + i] = s_bounds[i];

    S32 n = 0;
    for (S32 i = 1; i < NbObjets && n < DS_MAP_ACTORS; i++) {
        const T_OBJET *o = &ListObjet[i];
        if (o->WorkFlags & OBJ_DEAD)
            continue;
        if (o->Flags & (INVISIBLE | SPRITE_3D | OBJ_BACKGROUND | SPRITE_CLIP | OBJ_CARRIER))
            continue;
        if (o->GenBody == 255)
            continue;
        const S32 x = o->Obj.X, z = o->Obj.Z;
        if (x < 0 || z < 0 || x >= CUBE_UNITS || z >= CUBE_UNITS)
            continue;
        if (!IsSeen((x - s_originX) / SIZE_BRICK_XZ, (z - s_originZ) / SIZE_BRICK_XZ))
            continue;
        const S32 kind = (o->Flags & PUSHABLE) ? DS_MAP_PUSHABLE : DS_MAP_ACTOR;
        out[17 + n] = (x >> 3) | ((z >> 3) << 12) | (kind << 24);
        n++;
    }
    out[14] = n;
    out[15] = s_originX;
    out[16] = s_originZ;
    return 17 + n;
}
