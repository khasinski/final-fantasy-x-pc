#ifndef FFX_MAP_EXTRA_H
#define FFX_MAP_EXTRA_H

#include <stddef.h>
#include <stdint.h>

typedef struct MapExtra {
    int map;
    uint64_t node;
    float x, z;      /* the move, or for a turn the vertical line to turn about */
    int turn;        /* a quarter turn: a wall along z goes on along -x */
    float shade;     /* of the colour of the copy */
} MapExtra;

/* The entries of one map, in a row. */
const MapExtra *mapExtras(int map, size_t *count);

#endif
