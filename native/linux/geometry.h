// Screen coordinates on Linux, and the command of the autostart file. Needs no GTK, so it can be tested
// without a display.
//
// "Desktop" means GDK units across all monitors, whose top left corner can be negative. An image has
// device pixels; `scale` of them make one unit.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { int x, y, w, h; } SpatterRect;
typedef struct { double x, y; } SpatterPoint;

// The area between two corners of a drag, in any order. `origin` is added: it is the place of the picker
// window on the desktop when the corners count from that window. False when it is too small to be meant.
bool spatter_drag_rect(SpatterPoint a, SpatterPoint b, SpatterPoint origin, SpatterRect *out);

// The monitor that contains the point, or the nearest one. -1 when there is none.
int spatter_monitor_at(const SpatterRect *monitors, int count, int x, int y);

// The smallest area that contains all monitors.
SpatterRect spatter_desktop_of(const SpatterRect *monitors, int count);

// Where the desktop area `r` lies in an image of the whole desktop. False when it is not in it.
bool spatter_rect_in_image(SpatterRect r, SpatterRect desktop, uint64_t image_w, uint64_t image_h, SpatterRect *out);

// A desktop place in device pixels, as X11 tools count
int spatter_to_pixels(int units, int scale);

// The value of Exec= that starts the program `path`, by the rules of the Desktop Entry Specification.
// False when it does not fit, or when the path cannot be written in such a file.
bool spatter_exec_value(const char *path, char *out, size_t size);
