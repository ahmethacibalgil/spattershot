// The shipped source itself, so the test cannot drift from what Linux builds.
#include "../linux/geometry.c"
#include <string.h>

// Every function returns 0, or the number of the line whose check failed.
#define CHECK(ok) do { if (!(ok)) return __LINE__; } while (0)

static bool same(SpatterRect a, SpatterRect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

int32_t geometry_pick(void) {
    SpatterRect r;
    // The picker covers the right one of two monitors; its window starts at 1920.
    CHECK(spatter_drag_rect((SpatterPoint){ 300, 200 }, (SpatterPoint){ 100, 50 }, (SpatterPoint){ 1920, 0 }, &r));
    CHECK(same(r, (SpatterRect){ 2020, 50, 200, 150 }));
    // A monitor to the left of the first one has negative places.
    CHECK(spatter_drag_rect((SpatterPoint){ 10.4, 10.6 }, (SpatterPoint){ 30, 40 }, (SpatterPoint){ -1280, -20 }, &r));
    CHECK(same(r, (SpatterRect){ -1270, -9, 20, 29 }));
    CHECK(!spatter_drag_rect((SpatterPoint){ 5, 5 }, (SpatterPoint){ 8, 90 }, (SpatterPoint){ 0, 0 }, &r));
    return 0;
}

int32_t geometry_monitors(void) {
    const SpatterRect two[] = { { 0, 0, 1920, 1080 }, { 1920, 200, 1280, 720 } };
    CHECK(spatter_monitor_at(two, 2, 1919, 0) == 0 && spatter_monitor_at(two, 2, 1920, 200) == 1);
    CHECK(spatter_monitor_at(two, 2, 3199, 919) == 1);
    CHECK(spatter_monitor_at(two, 2, 2500, 10) == 1);  // in the corner that no monitor shows
    CHECK(spatter_monitor_at(two, 2, -50, 5000) == 0 && spatter_monitor_at(two, 0, 1, 1) == -1);
    CHECK(same(spatter_desktop_of(two, 2), (SpatterRect){ 0, 0, 3200, 1080 }));
    const SpatterRect left[] = { { 0, 0, 1920, 1080 }, { -1280, -100, 1280, 720 } };
    CHECK(same(spatter_desktop_of(left, 2), (SpatterRect){ -1280, -100, 3200, 1180 }));
    return 0;
}

int32_t geometry_pixels(void) {
    SpatterRect r;
    const SpatterRect desk = { -1280, 0, 3200, 1080 };
    CHECK(spatter_rect_in_image((SpatterRect){ -1280, 0, 1280, 720 }, desk, 3200, 1080, &r) && same(r, (SpatterRect){ 0, 0, 1280, 720 }));
    // The image has two pixels for each unit.
    CHECK(spatter_rect_in_image((SpatterRect){ 100, 50, 30, 20 }, desk, 6400, 2160, &r) && same(r, (SpatterRect){ 2760, 100, 60, 40 }));
    // Partly outside: cut. Fully outside, or no desktop: refused, never the whole image.
    CHECK(spatter_rect_in_image((SpatterRect){ 1900, 1000, 100, 200 }, desk, 3200, 1080, &r) && same(r, (SpatterRect){ 3180, 1000, 20, 80 }));
    CHECK(!spatter_rect_in_image((SpatterRect){ 5000, 0, 10, 10 }, desk, 3200, 1080, &r));
    CHECK(!spatter_rect_in_image((SpatterRect){ 0, 0, 10, 10 }, (SpatterRect){ 0, 0, 0, 0 }, 3200, 1080, &r));
    CHECK(spatter_to_pixels(-300, 2) == -600 && spatter_to_pixels(300, 0) == 300);
    return 0;
}

static bool exec_is(const char *path, const char *want) {
    char out[64];
    return spatter_exec_value(path, out, sizeof(out)) && strcmp(out, want) == 0;
}

int32_t geometry_exec(void) {
    char small[8];
    CHECK(exec_is("/usr/bin/spattershot", "\"/usr/bin/spattershot\""));
    CHECK(exec_is("/opt/My Apps/s", "\"/opt/My Apps/s\""));
    CHECK(exec_is("/a%f/$HOME/`x`", "\"/a%%f/\\\\$HOME/\\\\`x\\\\`\""));
    CHECK(exec_is("/a\"b\\c", "\"/a\\\\\"b\\\\\\\\c\""));
    CHECK(!spatter_exec_value("/a\nExec=evil", small, sizeof(small)) && !spatter_exec_value("", small, sizeof(small)));
    CHECK(spatter_exec_value("/abcd", small, sizeof(small)) && !spatter_exec_value("/abcde", small, sizeof(small)));
    return 0;
}
