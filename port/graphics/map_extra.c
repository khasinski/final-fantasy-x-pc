/* Extra pieces for maps that end where a 4:3 screen ends. Each entry draws one node of the map a second time, moved or turned,
 * so that it uses the textures of the room itself. Nothing is added on a 4:3 screen, and the files of the game are not changed.
 * A node is named by a hash of its data (hashMapNode in draw_map.c). Positions are in the units of the map. */
#include "map_extra.h"
#include <stddef.h>

static const MapExtra s_Extra[] = {
    /* Besaid, the Crusaders lodge by day: the bedroom has no left wall and no floor beyond it. */
    { 77, 0x0537a4cb2492ccbdull, -3.5f, 7.5f, 1, 1.0f },      /* the curtain wall, turned to go on to the left */
    { 77, 0x23473e0be670c08cull, -3.5f, 0.0f, 0, 0.55f },     /* the floor beside it, without the light of the window */
    { 77, 0x573857bcfa0b764cull, -3.5f, 0.0f, 0, 0.55f },
};

const MapExtra *mapExtras(int map, size_t *count)
{
    size_t first = 0, n = sizeof(s_Extra) / sizeof(s_Extra[0]), last;

    while (first < n && s_Extra[first].map != map) {
        first++;
    }
    for (last = first; last < n && s_Extra[last].map == map; last++) {
    }
    *count = last - first;
    return s_Extra + first;
}
