/* Report what cursor the X server is actually drawing.
 *
 *   cursorcheck
 *
 * Reading the window's XtCursor property looks like the obvious way to do
 * this and does not work: on this server XDefineCursor reports success and
 * still leaves no readable property, so a checker built that way reports
 * "None" no matter what the engine did. That is a broken test, not a broken
 * engine.
 *
 * XFixes can ask the server for the cursor image itself, which is what is
 * actually on screen. A 1x1 image is the blank cursor.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xfixes.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(void) {
	Display *d = XOpenDisplay(NULL);
	if (!d) { printf("no display\n"); return 1; }

	int event_base, error_base;
	if (!XFixesQueryExtension(d, &event_base, &error_base)) {
		printf("XFixes not available\n"); return 2;
	}

	XFixesCursorImage *img = XFixesGetCursorImage(d);
	if (!img) { printf("could not read the cursor image\n"); return 3; }

	/* a blank cursor is 1x1 with nothing in it */
	int all_zero = 1;
	long nonzero = 0;
	for (int y = 0; y < img->height; y++) {
		for (int x = 0; x < img->width; x++) {
			if (img->pixels[y * img->width + x] != 0) {
				all_zero = 0;
				nonzero++;
			}
		}
	}

	printf("cursor image %dx%d at (%d,%d), %ld of %d pixels set",
	       img->width, img->height, img->x, img->y,
	       nonzero, img->width * img->height);

	if (img->width <= 1 && img->height <= 1) {
		printf("  -> BLANK, nothing is drawn\n");
	} else if (all_zero) {
		printf("  -> transparent everywhere, nothing is drawn\n");
	} else {
		printf("  -> a real cursor is visible\n");
	}

	XFree(img);
	XCloseDisplay(d);
	return 0;
}