/* Send a key to the engine window for manual testing.
 *
 * Raises and focuses the window first: XTEST delivers keystrokes to whatever
 * has input focus, so if a terminal has focus the engine never sees them and
 * the frame does not change. That failure looks exactly like "the key does
 * nothing", which is why this is done here rather than left to the caller.
 *
 *   keys <key> [ms]      key: Up Down Left Right space or any single char
 */
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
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

static KeySym sym_of(const char *s) {
	if (!strcmp(s, "Up"))     return XK_Up;
	if (!strcmp(s, "Down"))   return XK_Down;
	if (!strcmp(s, "Left"))   return XK_Left;
	if (!strcmp(s, "Right"))  return XK_Right;
	if (!strcmp(s, "space"))  return XK_space;
	if (!strcmp(s, "shift"))  return XK_Shift_L;
	if (!strcmp(s, "Escape")) return XK_Escape;
	if (!strcmp(s, "F11"))    return XK_F11;
	if (!strcmp(s, "F12"))    return XK_F12;
	if (strlen(s) == 1)       return (KeySym)(unsigned char)s[0];
	/* Anything else: X11 accepts a raw keysym value, so 0xFFxx still works. */
	return (KeySym)strtol(s, NULL, 0);
}

int main(int argc, char **argv) {
	if (argc < 2) { printf("usage: keys <key> [ms]\n"); return 1; }
	Display *d = XOpenDisplay(NULL);
	if (!d) { printf("no display\n"); return 1; }

	walk(d, DefaultRootWindow(d));
	if (!found) { printf("engine window not found\n"); return 2; }

	XRaiseWindow(d, found);
	XSetInputFocus(d, found, RevertToParent, CurrentTime);
	XSync(d, False);
	usleep(120000);

	KeyCode kc = XKeysymToKeycode(d, sym_of(argv[1]));
	if (!kc) { printf("no keycode for %s\n", argv[1]); return 3; }
	int ms = argc > 2 ? atoi(argv[2]) : 300;

	XTestFakeKeyEvent(d, kc, True,  CurrentTime); XFlush(d);
	usleep(ms * 1000);
	XTestFakeKeyEvent(d, kc, False, CurrentTime); XFlush(d);
	XCloseDisplay(d);
	return 0;
}