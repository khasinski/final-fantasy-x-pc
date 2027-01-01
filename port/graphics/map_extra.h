#ifndef FFX_MAP_EXTRA_H
#define FFX_MAP_EXTRA_H

#include <stddef.h>
#include <stdint.h>

typedef struct MapExtra {
    int map;
    uint64_t node;
    float x, y, z;   /* the move, or for a turn the vertical line to turn about; up is -y */
    int turn;        /* a quarter turn: a wall along z goes on along -x */
    float shade;     /* of the colour of the copy */
} MapExtra;

/* A node that is not drawn on a wide screen while the camera is inside the box around it: the picture then cuts through the
 * node, and only the added sides of a wide screen show the cut. */
typedef struct MapCut {
    uint64_t node;
    float min[3], max[3];
} MapCut;

/* A battle map is not the map of the save, so the node alone names the place. */
int mapCut(uint64_t node, const float eye[3]);

/* The entries of one map, in a row. */
const MapExtra *mapExtras(int map, size_t *count);

#endif
