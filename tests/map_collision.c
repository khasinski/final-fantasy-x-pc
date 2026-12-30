/* Floor selection uses collision space, where Y increases downwards. */
#include "ffx/id_map.h"
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void)
{
    /* Omega Ruins, map 590. A scripted jump restores collision between two floors. */
    float scale = 282.6819153f / 10.0f;
    float landing = 230.471069336f * scale;
    GuideVtx a = {0, 6515, 0, 0}, b = {0, 6515, 1, 0}, c = {1, 6515, 0, 0};
    GuideVtx *vertices[] = {&a, &b, &c};

    CHECK(landing == 6515.00048828125f);
    CHECK(Sg_IdCanLand(6515, landing, vertices));
    CHECK(Sg_IdCanLand(6515, 6515.0f, vertices));
    CHECK(Sg_IdCanLand(6515, 6514.5f, vertices));
    CHECK(!Sg_IdCanLand(6515, 6515.0009765625f, vertices));
    CHECK(!Sg_IdCanLand(6515, 7484.773438f, vertices));

    /* Do not widen the truncated integer height of a slope. */
    c.y++;
    CHECK(!Sg_IdCanLand(6515, landing, vertices));
    c.y--;
    b.y--;
    CHECK(!Sg_IdCanLand(6515, landing, vertices));

    /* One step toward positive infinity can be smaller at a negative power of two. */
    a.y = b.y = c.y = -4096;
    CHECK(Sg_IdCanLand(-4096, -4095.999755859375f, vertices));
    CHECK(!Sg_IdCanLand(-4096, -4095.99951171875f, vertices));

    /* Airship hymn, event 255. Only Z separates the fixed and new actors. */
    scale = 69.7759170532f;
    CHECK(Sg_IdOverlapDelta(-235.327316284f, scale) == 0.0f);
    CHECK(Sg_IdOverlapDelta(346.810882568f, scale) == 0.000030517578125f);
    CHECK(Sg_IdOverlapDelta(-346.810882568f, scale) == -0.000030517578125f);
    CHECK(Sg_IdOverlapDelta(0.0f, scale) == 0.0f);
    CHECK(Sg_IdOverlapDelta(1.0f, scale) == 0.0f);
    return 0;
}
