#include "DS_MAP.H"

#include "C_EXTERN.H"
#include "CONTROL.H"
#include "DIRECTORIES.H"
#include "GRILLE.H"

#include <SYSTEM/DS_LINK.H>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The picture: 4 pixels a brick (512 world units), 64 bricks a side. */
#define MAP_CELLS 64
#define MAP_PX 4
#define MAP_SIZE (MAP_CELLS * MAP_PX)
#define MAP_UNITS_PER_PX (SIZE_BRICK_XZ / MAP_PX)

/* The brick block header, as GRILLE.CPP skips it. */
#define DS_HEADER_BLOCK 3

/* How many bricks above the hero's feet an interior is still drawn: enough for
   the walls of the room he is in, not the floor above it. */
#define SLICE_ABOVE 6
/* An interior is redrawn when the hero has stood this many bricks off the floor
   it was drawn for, for this many polls (a jump is not a new floor). */
#define FLOOR_STEP 2
#define FLOOR_POLLS 30

/* The whole scene as drawn, and what is published: only the cells the hero
   has seen. */
static U32 s_full[MAP_SIZE * MAP_SIZE];
static U32 s_map[MAP_SIZE * MAP_SIZE];
static S32 s_gen = 0;

/* World height of each cell's top as drawn; NO_CELL where nothing is. */
#define NO_CELL (-0x7FFFFFFF)
static S32 s_cellY[MAP_CELLS][MAP_CELLS];

/* What the player has seen, a bit a brick, by scene. Kept in the user folder
   between runs, so the map does not show what the top screen has not. */
#define SEEN_SCENES 256
#define SEEN_BYTES (MAP_CELLS * MAP_CELLS / 8)
#define SEEN_FILE "dsmap.bin"
#define SEEN_MAGIC 0x314D5344u /* "DSM1" */
/* How often (in polls) the view is checked for new ground, and the seen file
   written while it has news. */
#define SEEN_POLLS 6
#define SEEN_SAVE_POLLS 600
/* Outdoors the far ground is fogged, so seeing it stops this many bricks out. */
#define SEEN_RANGE_OUTDOORS 24
static U8 s_seen[SEEN_SCENES][SEEN_BYTES];
static S32 s_seenLoaded = 0;
static S32 s_seenDirty = 0;
static S32 s_seenPolls = 0;
static S32 s_savePolls = 0;

/* What the picture shows now. */
static S32 s_haveKey = 0;
static S32 s_keyMode, s_keyIsland, s_keyCube, s_keyLevel;
static const void *s_keyData;
static S32 s_offFloorPolls = 0;
static S32 s_bounds[4] = {0, 0, MAP_CELLS - 1, MAP_CELLS - 1};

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
            s_full[(cz * MAP_PX + y) * MAP_SIZE + cx * MAP_PX + x] = c;
}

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
    static S32 h[MAP_CELLS][MAP_CELLS];
    S32 top = level + SLICE_ABOVE;
    if (top > SIZE_CUBE_Y)
        top = SIZE_CUBE_Y;
    if (top < 1)
        top = 1;

    S32 x0 = MAP_CELLS, z0 = MAP_CELLS, x1 = -1, z1 = -1;
    for (S32 z = 0; z < MAP_CELLS; z++) {
        for (S32 x = 0; x < MAP_CELLS; x++) {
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

    for (S32 z = 0; z < MAP_CELLS; z++) {
        for (S32 x = 0; x < MAP_CELLS; x++) {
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
                const S32 n = (nx < 0 || nz < 0 || nx >= MAP_CELLS || nz >= MAP_CELLS) ? 0 : h[nz][nx];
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
                    s_full[(z * MAP_PX + pz) * MAP_SIZE + x * MAP_PX + px] = edge;
                }
            }
        }
    }

    if (x1 < 0) {
        x0 = z0 = 0;
        x1 = z1 = MAP_CELLS - 1;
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

static void DrawExterior(void) {
    S32 hmin = 0x7FFF, hmax = -0x7FFF;
    for (S32 i = 0; i < 65 * 65; i++) {
        if (MapSommetY[i] < hmin) hmin = MapSommetY[i];
        if (MapSommetY[i] > hmax) hmax = MapSommetY[i];
    }

    for (S32 dz = 0; dz < MAP_CELLS; dz++) {
        for (S32 dx = 0; dx < MAP_CELLS; dx++) {
            const T_HALF_POLY *poly = &MapPolyGround[dz * 64 * 2 + dx * 2];
            const S32 i0 = dz * 65 + dx;
            const S32 height = (MapSommetY[i0] + MapSommetY[i0 + 1] + MapSommetY[i0 + 65] + MapSommetY[i0 + 66]) / 4;
            const S32 light = MapIntensity[i0] & 15;
            const S32 depth = MapIntensity[i0] >> 4;
            s_cellY[dz][dx] = height;
            for (S32 py = 0; py < MAP_PX; py++) {
                for (S32 px = 0; px < MAP_PX; px++) {
                    /* Which half of the square this pixel is in, as CalculAltitudeObjet. */
                    const S32 x = px * MAP_UNITS_PER_PX + MAP_UNITS_PER_PX / 2;
                    const S32 z = py * MAP_UNITS_PER_PX + MAP_UNITS_PER_PX / 2;
                    const S32 right = poly->Sens == 0 ? (x >= z) : (511 - x <= z);
                    s_full[(dz * MAP_PX + py) * MAP_SIZE + dx * MAP_PX + px] =
                        GroundColour(&poly[right], height, hmin, hmax, light, depth);
                }
            }
        }
    }

    /* Houses, trees, rocks: their footprints. */
    for (S32 n = 0; ListDecors != NULL && n < NbObjDecors; n++) {
        const T_DECORS *d = &ListDecors[n];
        if (d->Body & DEC_INVISIBLE)
            continue;
        if (d->XMax - d->XMin > 8192 || d->ZMax - d->ZMin > 8192)
            continue;
        S32 u0 = d->XMin / MAP_UNITS_PER_PX, u1 = d->XMax / MAP_UNITS_PER_PX;
        S32 v0 = d->ZMin / MAP_UNITS_PER_PX, v1 = d->ZMax / MAP_UNITS_PER_PX;
        if (u1 < 0 || v1 < 0 || u0 >= MAP_SIZE || v0 >= MAP_SIZE)
            continue;
        if (u0 < 0) u0 = 0;
        if (v0 < 0) v0 = 0;
        if (u1 >= MAP_SIZE) u1 = MAP_SIZE - 1;
        if (v1 >= MAP_SIZE) v1 = MAP_SIZE - 1;
        for (S32 v = v0; v <= v1; v++) {
            for (S32 u = u0; u <= u1; u++) {
                const S32 edge = u == u0 || u == u1 || v == v0 || v == v1;
                s_full[v * MAP_SIZE + u] = edge ? Rgb(36, 30, 26) : Rgb(112, 98, 84);
            }
        }
    }

    s_bounds[0] = s_bounds[1] = 0;
    s_bounds[2] = s_bounds[3] = MAP_CELLS - 1;
}

/* ------------------------------------------------------------------ common */

/* The ways out of the scene (change-cube zones), in the game's gold. */
static void DrawExits(void) {
    const U32 gold = Rgb(0xFA, 0xDC, 0x78);
    for (S32 n = 0; ListZone != NULL && n < NbZones; n++) {
        const T_ZONE *zn = &ListZone[n];
        if (zn->Type != 0)
            continue;
        S32 u0 = zn->X0 / MAP_UNITS_PER_PX, u1 = zn->X1 / MAP_UNITS_PER_PX;
        S32 v0 = zn->Z0 / MAP_UNITS_PER_PX, v1 = zn->Z1 / MAP_UNITS_PER_PX;
        if (u0 > u1) { S32 t = u0; u0 = u1; u1 = t; }
        if (v0 > v1) { S32 t = v0; v0 = v1; v1 = t; }
        if (u1 < 0 || v1 < 0 || u0 >= MAP_SIZE || v0 >= MAP_SIZE)
            continue;
        if (u0 < 0) u0 = 0;
        if (v0 < 0) v0 = 0;
        if (u1 >= MAP_SIZE) u1 = MAP_SIZE - 1;
        if (v1 >= MAP_SIZE) v1 = MAP_SIZE - 1;
        for (S32 v = v0; v <= v1; v++) {
            for (S32 u = u0; u <= u1; u++) {
                U32 *p = &s_full[v * MAP_SIZE + u];
                const S32 edge = u == u0 || u == u1 || v == v0 || v == v1;
                *p = edge ? gold : Mix(*p, gold, 110);
            }
        }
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
    if (CubeMode == 0)
        DrawInterior(level);
    else
        DrawExterior();
    DrawExits();
}

/* ---------------------------------------------------------------- seen */

static void SeenLoad(void) {
    s_seenLoaded = 1;
    char path[ADELINE_MAX_PATH];
    GetCfgPath(path, ADELINE_MAX_PATH, SEEN_FILE);
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return;
    U8 head[4];
    if (fread(head, 1, 4, f) == 4 &&
        ((U32)head[0] | (U32)head[1] << 8 | (U32)head[2] << 16 | (U32)head[3] << 24) == SEEN_MAGIC) {
        if (fread(s_seen, 1, sizeof(s_seen), f) != sizeof(s_seen))
            memset(s_seen, 0, sizeof(s_seen));
    }
    fclose(f);
}

static void SeenSave(void) {
    if (!s_seenDirty)
        return;
    s_seenDirty = 0;
    char path[ADELINE_MAX_PATH];
    GetCfgPath(path, ADELINE_MAX_PATH, SEEN_FILE);
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return;
    const U8 head[4] = {(U8)SEEN_MAGIC, (U8)(SEEN_MAGIC >> 8), (U8)(SEEN_MAGIC >> 16), (U8)(SEEN_MAGIC >> 24)};
    fwrite(head, 1, 4, f);
    fwrite(s_seen, 1, sizeof(s_seen), f);
    fclose(f);
}

/* The seen bits of this scene, or NULL for a scene number past the table (it
   is then shown whole). */
static U8 *SeenOf(S32 cube) { return (cube >= 0 && cube < SEEN_SCENES) ? s_seen[cube] : NULL; }

static inline S32 IsSeen(const U8 *seen, S32 x, S32 z) {
    if (seen == NULL)
        return 1;
    if (x < 0 || z < 0 || x >= MAP_CELLS || z >= MAP_CELLS)
        return 0;
    const S32 bit = z * MAP_CELLS + x;
    return seen[bit >> 3] >> (bit & 7) & 1;
}

/* Marks the cells whose ground lands on the top screen now, and the hero's
   own surroundings. Returns how many were new. */
static S32 SeeView(U8 *seen, const T_OBJET *hero) {
    if (seen == NULL)
        return 0;
    const S32 keep[5] = {X0, Y0, Z0, Xp, Yp};
    const S32 hx = hero->Obj.X / SIZE_BRICK_XZ, hz = hero->Obj.Z / SIZE_BRICK_XZ;
    S32 fresh = 0;
    for (S32 z = 0; z < MAP_CELLS; z++) {
        for (S32 x = 0; x < MAP_CELLS; x++) {
            const S32 bit = z * MAP_CELLS + x;
            if (seen[bit >> 3] >> (bit & 7) & 1)
                continue;
            if (s_cellY[z][x] == NO_CELL)
                continue;
            S32 in = abs(x - hx) <= 2 && abs(z - hz) <= 2;
            if (!in && (CubeMode == 0 || (abs(x - hx) <= SEEN_RANGE_OUTDOORS && abs(z - hz) <= SEEN_RANGE_OUTDOORS))) {
                S32 sx, sy;
                in = ScreenOf(x * SIZE_BRICK_XZ + SIZE_BRICK_XZ / 2, s_cellY[z][x], z * SIZE_BRICK_XZ + SIZE_BRICK_XZ / 2,
                              &sx, &sy) &&
                     sx >= 0 && sy >= 0 && sx < (S32)ModeDesiredX && sy < (S32)ModeDesiredY;
            }
            if (in) {
                seen[bit >> 3] |= (U8)(1 << (bit & 7));
                fresh++;
            }
        }
    }
    X0 = keep[0];
    Y0 = keep[1];
    Z0 = keep[2];
    Xp = keep[3];
    Yp = keep[4];
    if (fresh)
        s_seenDirty = 1;
    return fresh;
}

/* Publishes the drawn scene with what has not been seen left clear. */
static void Publish(const U8 *seen) {
    for (S32 z = 0; z < MAP_CELLS; z++) {
        for (S32 x = 0; x < MAP_CELLS; x++) {
            const S32 show = IsSeen(seen, x, z);
            for (S32 y = 0; y < MAP_PX; y++) {
                const S32 at = (z * MAP_PX + y) * MAP_SIZE + x * MAP_PX;
                if (show)
                    memcpy(s_map + at, s_full + at, sizeof(U32) * MAP_PX);
                else
                    memset(s_map + at, 0, sizeof(U32) * MAP_PX);
            }
        }
    }
    DsLink_PublishAsset(DS_ASSET_MAP, s_map, MAP_SIZE, MAP_SIZE);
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
        return 15;

    const T_OBJET *hero = &ListObjet[NUM_PERSO];
    S32 level = 0;
    if (CubeMode == 0) {
        level = hero->Obj.Y >> 8;
        if (level < 0) level = 0;
        if (level > SIZE_CUBE_Y) level = SIZE_CUBE_Y;
    }

    const void *data = CubeMode == 0 ? (const void *)BufCube : (const void *)MapPolyGround;
    const S32 sameScene = s_haveKey && s_keyMode == CubeMode && s_keyIsland == Island && s_keyCube == NumCube &&
                          s_keyData == data;
    S32 redraw = !sameScene;
    if (sameScene && CubeMode == 0) {
        const S32 off = level - s_keyLevel;
        if (off >= FLOOR_STEP || off <= -FLOOR_STEP)
            redraw = ++s_offFloorPolls >= FLOOR_POLLS;
        else
            s_offFloorPolls = 0;
    }
    if (!s_seenLoaded)
        SeenLoad();
    U8 *seen = SeenOf(NumCube);
    if (redraw) {
        SeenSave();
        s_haveKey = 1;
        s_keyMode = CubeMode;
        s_keyIsland = Island;
        s_keyCube = NumCube;
        s_keyData = data;
        s_keyLevel = level;
        s_offFloorPolls = 0;
        Redraw(level);
        SeeView(seen, hero);
        Publish(seen);
        s_seenPolls = 0;
    } else if (++s_seenPolls >= SEEN_POLLS) {
        s_seenPolls = 0;
        if (SeeView(seen, hero))
            Publish(seen);
    }
    if (++s_savePolls >= SEEN_SAVE_POLLS) {
        s_savePolls = 0;
        SeenSave();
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
        if (x < 0 || z < 0 || x >= MAP_CELLS * SIZE_BRICK_XZ || z >= MAP_CELLS * SIZE_BRICK_XZ)
            continue;
        if (!IsSeen(seen, x / SIZE_BRICK_XZ, z / SIZE_BRICK_XZ))
            continue;
        const S32 kind = (o->Flags & PUSHABLE) ? DS_MAP_PUSHABLE : DS_MAP_ACTOR;
        out[15 + n] = (x >> 3) | ((z >> 3) << 12) | (kind << 24);
        n++;
    }
    out[14] = n;
    return 15 + n;
}
