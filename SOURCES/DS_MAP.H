#pragma once

#include <SYSTEM/ADELINE_TYPES.H>

/* The local map the dual-screen panel shows (SOURCES/DS_BRIDGE.CPP).
 *
 * A picture of the scene seen from above, drawn from what the engine already
 * holds (the interior's brick grid, or the exterior's terrain and decors), and
 * the positions that move over it: the hero, the other actors, and which way
 * the camera looks, so the panel can turn the map to match the top screen.
 *
 * The picture is redrawn when the scene changes, or in an interior when the
 * hero changes floor; the positions are read every poll. Reads only. */

/* Asset id of the picture (DsLink_CopyAsset). 4 pixels per brick, 256x256:
   pixel (u, v) is world (u * 128, v * 128) in x and z. */
#define DS_ASSET_MAP 250

/* State slots it writes, from DS_MAP_FIRST:
 *   +0  map generation (changes when a new picture is out; 0 none yet)
 *   +1  1 while the map is live (in a scene, no modal)
 *   +2  hero x   +3 hero z (world units)
 *   +4  hero facing x  +5 facing z (unit vector * 1024, world)
 *   +6  the world direction the top screen's right is, x  +7 z  (* 1024)
 *   +8  the world direction the top screen's up is, x     +9 z  (* 1024)
 *   +10..+13  the drawn area, in bricks: x0, z0, x1, z1
 *   +14 actor count n (<= DS_MAP_ACTORS)
 *   +15..+15+n-1 actors: (x >> 3) | (z >> 3) << 12 | kind << 24
 */
#define DS_MAP_FIRST 33
#define DS_MAP_ACTORS 32
#define DS_MAP_SLOTS (15 + DS_MAP_ACTORS)

/* Kinds of actor marks. */
enum { DS_MAP_ACTOR = 1, DS_MAP_PUSHABLE = 2 };

/* Fills st[DS_MAP_FIRST ..]; `live` is whether the hero is in a scene with no
   modal up. Returns the number of slots used past DS_MAP_FIRST. */
S32 DsMap_Update(S32 *st, S32 live);
