/* Move the pointer, for testing the mouse look path end to end.
 *
 *   mousemove <dx> <dy> [steps]
 *
 * Sends relative warps rather than absolute ones: with the engine holding a
 * pointer grab the cursor is pinned to the window centre, so what matters is
 * how far it travelled, not where it ended up. Breaking the move into steps
 * matters too, because the engine warps the pointer back to the centre after
 * every event and a single jump would be reported as one huge delta.
 */
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
	if (argc < 3) { printf("usage: mousemove <dx> <dy> [steps]\n"); return 1; }
	Display *d = XOpenDisplay(NULL);
	if (!d) { printf("no display\n"); return 1; }

	int dx = atoi(argv[1]);
	int dy = atoi(argv[2]);
	int steps = argc > 3 ? atoi(argv[3]) : 20;
	if (steps < 1) steps = 1;


	Window root = DefaultRootWindow(d);

	for (int i = 1; i <= steps; ++i) {
		/* Re-read the pointer every step and warp by one step's worth from
		   where it is NOW. The engine warps the pointer back to the window
		   centre after each event it handles, so a tool that warps to
		   positions computed from a single stale reading produces a huge
		   delta every step instead of a smooth drag. */
		Window dummy_root, dummy_child;
		int rx = 0, ry = 0, wx = 0, wy = 0;
		unsigned int dummy_mask;
		XQueryPointer(d, root, &dummy_root, &dummy_child,
		              &rx, &ry, &wx, &wy, &dummy_mask);
		XTestFakeMotionEvent(d, DefaultScreen(d),
		                     rx + dx / steps, ry + dy / steps, CurrentTime);
		XFlush(d);
		usleep(12000);
	}
	printf("moved %+d,%+d in %d steps\n", dx, dy, steps);
	XCloseDisplay(d);
	return 0;
}