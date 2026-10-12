/* Capture the engine window to a PPM, for comparing frames.
 *
 *   capture <name>
 *
 * Raises and focuses the window first: without a compositor backing store,
 * XGetImage on an obscured window reads back stale contents, which shows up
 * as every frame comparing identical no matter what the engine is drawing.
 *
 * Channels are unpacked from the image's own masks rather than assumed, so
 * this stays correct whether the visual lays bytes out as RGB or BGR. This
 * machine's visual is BGR in memory, and getting that wrong silently swaps
 * red and blue in every comparison.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Window found = 0;

static void walk(Display *d, Window w) {
	char *nm = NULL;
	XFetchName(d, w, &nm);
	if (nm && !strcmp(nm, "WINDOW NAME") && !found) found = w;
	if (nm) XFree(nm);
	Window r, p, *k = NULL;
	unsigned n = 0;
	if (!XQueryTree(d, w, &r, &p, &k, &n)) return;
	for (unsigned i = 0; i < n; i++) walk(d, k[i]);
	if (k) XFree(k);
}

int main(int argc, char **argv) {
	const char *out = argc > 1 ? argv[1] : "cap";
	Display *d = XOpenDisplay(NULL);
	if (!d) { printf("no display\n"); return 1; }

	walk(d, DefaultRootWindow(d));
	if (!found) { printf("engine window not found\n"); return 2; }

	XRaiseWindow(d, found);
	XSetInputFocus(d, found, RevertToParent, CurrentTime);
	XSync(d, False);
	usleep(80000);

	XWindowAttributes a;
	XGetWindowAttributes(d, found, &a);
	XImage *im = XGetImage(d, found, 0, 0, a.width, a.height, AllPlanes, ZPixmap);
	if (!im) { printf("XGetImage failed\n"); return 3; }

	char path[256];
	snprintf(path, sizeof path, "%s.ppm", out);
	FILE *f = fopen(path, "wb");
	if (!f) { printf("cannot write %s\n", path); return 4; }
	fprintf(f, "P6\n%d %d\n255\n", a.width, a.height);

	unsigned long rm = im->red_mask, gm = im->green_mask, bm = im->blue_mask;
	for (int y = 0; y < a.height; y++) {
		for (int x = 0; x < a.width; x++) {
			unsigned long p = XGetPixel(im, x, y);
			unsigned char rgb[3];
			rgb[0] = (unsigned char)(rm ? ((p & rm) * 255 / rm) : 0);
			rgb[1] = (unsigned char)(gm ? ((p & gm) * 255 / gm) : 0);
			rgb[2] = (unsigned char)(bm ? ((p & bm) * 255 / bm) : 0);
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
	XDestroyImage(im);
	printf("captured %dx%d -> %s\n", a.width, a.height, path);
	return 0;
}