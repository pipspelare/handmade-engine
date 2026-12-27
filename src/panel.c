/* See panel.h for the coordinate convention and why this emits clip space
   triangles rather than talking to Vulkan. */
#include "panel.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------- the font --
 *
 * A 3x5 bitmap font, stored as five characters per glyph, one per row, each
 * holding that row's three pixels as a digit 0-7. Readable in the source, which
 * matters more here than compactness: a font expressed as hex is unreviewable.
 *
 *   7 = ###     5 = #.#     4 = #..     2 = .#.     0 = ...
 *
 * Index is (char - 32), so printable ASCII maps directly and anything outside
 * it is rejected before indexing.
 */
static const char *glyphs[95] = {
	/* 0x20 space */ "00000",
	/* 0x21 !     */ "20202",
	/* 0x22 "     */ "22022",
	/* 0x23 #     */ "57575",
	/* 0x24 $     */ "74747",
	/* 0x25 %     */ "55755",
	/* 0x26 &     */ "55245",
	/* 0x27 '     */ "22000",
	/* 0x28 (     */ "12221",
	/* 0x29 )     */ "42224",
	/* 0x2a *     */ "52500",
	/* 0x2b +     */ "02720",
	/* 0x2c ,     */ "00022",
	/* 0x2d -     */ "00700",
	/* 0x2e .     */ "00002",
	/* 0x2f /     */ "11244",
	/* 0x30 0     */ "75557",
	/* 0x31 1     */ "26227",
	/* 0x32 2     */ "71747",
	/* 0x33 3     */ "71717",
	/* 0x34 4     */ "55711",
	/* 0x35 5     */ "74717",
	/* 0x36 6     */ "74757",
	/* 0x37 7     */ "71111",
	/* 0x38 8     */ "75757",
	/* 0x39 9     */ "75717",
	/* 0x3a :     */ "02020",
	/* 0x3b ;     */ "02022",
	/* 0x3c <     */ "12421",
	/* 0x3d =     */ "07070",
	/* 0x3e >     */ "42124",
	/* 0x3f ?     */ "71302",
	/* 0x40 @     */ "75747",
	/* 0x41 A     */ "75755",
	/* 0x42 B     */ "65656",
	/* 0x43 C     */ "74447",
	/* 0x44 D     */ "65556",
	/* 0x45 E     */ "74747",
	/* 0x46 F     */ "74744",
	/* 0x47 G     */ "74557",
	/* 0x48 H     */ "55755",
	/* 0x49 I     */ "72227",
	/* 0x4a J     */ "11157",
	/* 0x4b K     */ "55655",
	/* 0x4c L     */ "44447",
	/* 0x4d M     */ "57755",
	/* 0x4e N     */ "57775",
	/* 0x4f O     */ "75557",
	/* 0x50 P     */ "75744",
	/* 0x51 Q     */ "75571",
	/* 0x52 R     */ "75765",
	/* 0x53 S     */ "74717",
	/* 0x54 T     */ "72222",
	/* 0x55 U     */ "55557",
	/* 0x56 V     */ "55552",
	/* 0x57 W     */ "55775",
	/* 0x58 X     */ "55255",
	/* 0x59 Y     */ "55222",
	/* 0x5a Z     */ "71247",
	/* 0x5b [     */ "32223",
	/* 0x5c \     */ "44211",
	/* 0x5d ]     */ "32223",
	/* 0x5e ^     */ "20700",
	/* 0x5f _     */ "00007",
	/* 0x60 `     */ "42000",
	/* 0x61 a     */ "04755",
	/* 0x62 b     */ "45756",
	/* 0x63 c     */ "03443",
	/* 0x64 d     */ "15755",
	/* 0x65 e     */ "74757",
	/* 0x66 f     */ "74744",
	/* 0x67 g     */ "34717",
	/* 0x68 h     */ "45755",
	/* 0x69 i     */ "20222",
	/* 0x6a j     */ "10157",
	/* 0x6b k     */ "45655",
	/* 0x6c l     */ "44447",
	/* 0x6d m     */ "07755",
	/* 0x6e n     */ "05755",
	/* 0x6f o     */ "05557",
	/* 0x70 p     */ "75744",
	/* 0x71 q     */ "75571",
	/* 0x72 r     */ "05744",
	/* 0x73 s     */ "04717",
	/* 0x74 t     */ "47447",
	/* 0x75 u     */ "05557",
	/* 0x76 v     */ "05552",
	/* 0x77 w     */ "05775",
	/* 0x78 x     */ "55255",
	/* 0x79 y     */ "15552",
	/* 0x7a z     */ "71247",
	/* 0x7b {     */ "32623",
	/* 0x7c |     */ "22222",
	/* 0x7d }     */ "32623",
	/* 0x7e ~     */ "03600",
};

const char *panel_glyph(char c) {
	int index = (int)(unsigned char)c - 32;
	if (index < 0 || index >= 95) {return NULL;}
	return glyphs[index];
}

/* Layout. Every size is a base value multiplied by panel_scale, so the panel
   can be made bigger or smaller by changing one number rather than by editing
   a dozen constants that have to stay in proportion with each other.
   The glyph is 3x5 pixels, so char_w and char_h stay tied to the font: only
   the scale changes, never the font's proportions. */
/* The two key hint lines and the name column allowance are defined once, up
   here, because the fit calculation has to measure the same strings the
   drawing code uses. Keeping a second hand-counted copy of the lengths is how
   the panel came to be budgeted for the wrong line. */
static const char *panel_hint_lines =
	"G PLACE  X SELECT  B DELETE\n"
	"- = SIZE  [ ] TURN  , . TINT  T RESET\n";
static const char *panel_hint_current = NULL;

/* How many characters of a library entry's name are shown. */
#define panel_name_columns 16

/* Widest the panel is allowed to get, in pixels. Beyond this the key hints are
   truncated. See the width note in panel_build. */
#define panel_max_width_px 520

#define panel_pad_base      8
#define panel_row_h_base   10
#define panel_swatch_base   7
#define panel_char_w_base   4
#define panel_char_h_base   5
#define panel_gap_base      4

/* 3x the base layout. */
#define panel_scale 3

#define panel_pad      (panel_pad_base  * panel_scale)
#define panel_row_h    (panel_row_h_base * panel_scale)
#define panel_swatch   (panel_swatch_base * panel_scale)
#define panel_char_w   (panel_char_w_base * panel_scale)
#define panel_char_h   (panel_char_h_base * panel_scale)
#define panel_gap      (panel_gap_base    * panel_scale)

/* Colours. The panel is dark and slightly blue so it reads as chrome against
   the warm terrain, and the highlight is amber to match the character marker. */
#define col_bg_r 0.09f
#define col_bg_g 0.10f
#define col_bg_b 0.13f
#define col_row_r 0.14f
#define col_row_g 0.15f
#define col_row_b 0.19f
#define col_sel_r 0.32f
#define col_sel_g 0.24f
#define col_sel_b 0.08f
#define col_fg_r 0.88f
#define col_fg_g 0.90f
#define col_fg_b 0.94f
#define col_dim_r 0.55f
#define col_dim_g 0.58f
#define col_dim_b 0.63f
#define col_edge_r 0.45f
#define col_edge_g 0.48f
#define col_edge_b 0.55f

/* ------------------------------------------------------------- emission -- */

/* How many library rows fit at full scale. A longer library scrolls rather than
   running off the edge; on a short window fewer rows are shown instead. */
#define panel_max_rows 12

/* The panel is sized for the window it is drawn in.
 *
 * A fixed scale is the wrong model: at 3x the layout is 465 pixels wide and
 * about 350 tall, which fits a normal window and does not fit a 320x240 one at
 * all. Rather than crop, the panel shrinks to fit and the row count follows
 * what is left. Cropping the footer is not acceptable because it holds the key
 * hints, which are the only record of the bindings.
 *
 * SCALE IS PASSED, NOT A MACRO. Every size below is derived from this local
 * value, so the same drawing code renders at any scale. The base numbers stay
 * constants, and the scale is the one thing that moves. */
typedef struct {
	int    scale;
	real32 pad, row_h, swatch, char_w, char_h, gap;
} panel_metrics;

/* Largest scale at which the chrome alone (everything except the library rows)
   fits the window. At least 1, so the panel stays readable even when the window
   is smaller than the minimum legible layout. */
static int panel_fit_scale(uint32_t screen_width, uint32_t screen_height) {
	/* Chrome at base scale: two pads, a title line, a gap, two summary rows,
	   a gap and two footer rows. */
	real32 chrome_h = 2.0f * (real32)panel_pad_base
	                + (real32)panel_char_h_base + (real32)panel_char_h_base /* title + gap */
	                + 2.0f * (real32)panel_row_h_base
	                + (real32)panel_row_h_base
	                + 2.0f * (real32)panel_row_h_base;

	/* Widest content at base scale.
	 *
	 * Two things compete: a library row, which is a swatch, a gap and up to
	 * panel_name_columns characters, and the two key hint lines. Both have to
	 * be measured from the strings themselves.
	 *
	 * The footer length was previously written as the constant 28, which is
	 * the length of footer_a. footer_b is longer, so the panel was budgeted
	 * for the wrong one and overflowed the window at scales that the fit test
	 * had approved. Counting the real strings removes the class of bug. */
	real32 row_w = (real32)panel_swatch_base + (real32)panel_gap_base
	             + (real32)panel_name_columns * (real32)panel_char_w_base
	             + 2.0f * (real32)panel_pad_base;

	panel_hint_current = panel_hint_lines;
	real32 hint_w = 0.0f;
	for (const char *h = panel_hint_lines; *h; ++h) {
		if (*h == '\n') {
			real32 line = (real32)strlen(panel_hint_current) * (real32)panel_char_w_base
			            + 2.0f * (real32)panel_pad_base;
			if (line > hint_w) {hint_w = line;}
			panel_hint_current = h + 1;
		}
	}
	{
		real32 line = (real32)strlen(panel_hint_current) * (real32)panel_char_w_base
		            + 2.0f * (real32)panel_pad_base;
		if (line > hint_w) {hint_w = line;}
	}

	real32 widest = row_w > hint_w ? row_w : hint_w;

	/* Keep a margin so the border is not flush against the screen edge. */
	real32 budget_w = (real32)screen_width - (real32)panel_pad_base;
	real32 budget_h = (real32)screen_height - (real32)panel_pad_base;

	/* Walk down from the preferred scale until the chrome and the widest
	   content both fit. The loop runs all the way to 1: at 320 pixels wide,
	   scale 2 overflows by six pixels, and an earlier version stopped one step
	   short and reported a scale that did not actually fit. */
	int scale = panel_scale;
	while (scale > 1 &&
	       (chrome_h * (real32)scale > budget_h ||
	        widest  * (real32)scale > budget_w)) {
		scale--;
	}
	return scale;
}

static void panel_metrics_init(panel_metrics *m, int scale) {
	m->scale   = scale;
	m->pad     = (real32)(panel_pad_base    * scale);
	m->row_h   = (real32)(panel_row_h_base * scale);
	m->swatch  = (real32)(panel_swatch_base * scale);
	m->char_w  = (real32)(panel_char_w_base * scale);
	m->char_h  = (real32)(panel_char_h_base * scale);
	m->gap     = (real32)(panel_gap_base    * scale);
}

/* Library rows that fit in what is left after the chrome. */
static int32 panel_rows_that_fit(int32 library_count, uint32_t screen_height,
                                 const panel_metrics *m) {

	real32 chrome_h = 2.0f * m->pad
	                + m->char_h + m->gap
	                + 2.0f * m->row_h
	                + m->gap
	                + 2.0f * m->row_h;

	real32 available = (real32)screen_height - 2.0f * m->pad - chrome_h;
	if (available < m->row_h) {return 0;}

	int32 fits = (int32)(available / m->row_h);
	if (fits > library_count) {fits = library_count;}
	if (fits > panel_max_rows) {fits = panel_max_rows;}
	return fits;
}

typedef struct {
	panel_vertex *out;
	uint32_t max;
	uint32_t written;
	uint32_t screen_w, screen_h;
	panel_metrics m;

	/* Right edge of the panel, in pixels. Text is clipped to this rather than
	   to the window: using the window allowed a character to be emitted
	   past the panel's own border, which is what made the panel 800 pixels
	   wide at a 520 pixel cap. */
	real32 right_edge;
} panel_ctx;

/* Pixel rectangle to clip space, top-left origin. Returns false when the quad
   will not fit, which is the only reason emission ever stops early. */
static bool panel_quad(panel_ctx *ctx,
                       float px, float py, float pw, float ph,
                       float r, float g, float b) {

	if (ctx->written + 6 > ctx->max) {return false;}

	/* Vulkan NDC: x right, y DOWN, so the top of the screen is y = -1. */
	float x0 = 2.0f * px / (float)ctx->screen_w - 1.0f;
	float x1 = 2.0f * (px + pw) / (float)ctx->screen_w - 1.0f;
	float y0 = 2.0f * py / (float)ctx->screen_h - 1.0f;
	float y1 = 2.0f * (py + ph) / (float)ctx->screen_h - 1.0f;

	/* Wound so the face survives the pipeline's backface culling. */
	panel_vertex *o = ctx->out + ctx->written;
	o[0].x = x0; o[0].y = y0; o[0].r = r; o[0].g = g; o[0].b = b;
	o[1].x = x0; o[1].y = y1; o[1].r = r; o[1].g = g; o[1].b = b;
	o[2].x = x1; o[2].y = y0; o[2].r = r; o[2].g = g; o[2].b = b;
	o[3].x = x1; o[3].y = y0; o[3].r = r; o[3].g = g; o[3].b = b;
	o[4].x = x0; o[4].y = y1; o[4].r = r; o[4].g = g; o[4].b = b;
	o[5].x = x1; o[5].y = y1; o[5].r = r; o[5].g = g; o[5].b = b;
	ctx->written += 6;
	return true;
}

static int panel_text(panel_ctx *ctx, float px, float py,
                      const char *text, float r, float g, float b) {

	float cursor = px;
	int drawn = 0;

	/* Anything past the panel's right edge is dropped, so the panel stays a
	   rectangle instead of growing a tail of text past its border. */
	for (const char *c = text; *c; ++c) {
		if (cursor + ctx->m.char_w > ctx->right_edge) {break;}
		const char *glyph = panel_glyph(*c);
		if (!glyph) {glyph = panel_glyph(' ');}
		if (!glyph) {continue;}

		if (*c == ' ') {
			cursor += ctx->m.char_w;
			continue;
		}

		for (int row = 0; row < 5; ++row) {
			int bits = glyph[row] - '0';
			for (int col = 0; col < 3; ++col) {
				/* bit 2 is the leftmost pixel. Each glyph pixel becomes a
				   panel_scale square, so the text grows with the panel
				   without the font itself changing. */
				if (bits & (1 << (2 - col))) {
					if (!panel_quad(ctx,
					                cursor + (float)col * (real32)ctx->m.scale,
					                py + (float)row * (real32)ctx->m.scale,
					                (real32)ctx->m.scale, (real32)ctx->m.scale,
					                r, g, b)) {
						return drawn;
					}
					drawn++;
				}
			}
		}
		cursor += ctx->m.char_w;
	}
	return drawn;
}

static int panel_text_width(const char *text, const panel_metrics *m) {
	int n = 0;
	for (const char *c = text; *c; ++c) {
		if ((unsigned char)*c < 32 || (unsigned char)*c > 126) {continue;}
		n++;
	}
	return (int)((real32)n * m->char_w);
}

/* ------------------------------------------------------------- the panel */

static void panel_outline(panel_ctx *ctx, float x, float y, float w, float h) {
	real32 t = (real32)ctx->m.scale;   /* border thickness tracks the scale */
	panel_quad(ctx, x, y, w, t, col_edge_r, col_edge_g, col_edge_b);
	panel_quad(ctx, x, y + h - t, w, t, col_edge_r, col_edge_g, col_edge_b);
	panel_quad(ctx, x, y, t, h, col_edge_r, col_edge_g, col_edge_b);
	panel_quad(ctx, x + w - t, y, t, h, col_edge_r, col_edge_g, col_edge_b);
}

uint32_t panel_build(panel_vertex *out, uint32_t max_vertices,
                     uint32_t screen_width, uint32_t screen_height,
                     const object_library *lib,
                     const object_world *world,
                     const panel_state *state) {

	if (!lib || lib->count <= 0) {return 0;}

	/* Scale to the window first. At full 3x the layout is about 465x350, which
	   fits a normal window but not a small one, and a clipped panel loses the
	   key hints, which are the only record of the bindings. */
	panel_metrics m;
	panel_metrics_init(&m, panel_fit_scale(screen_width, screen_height));

	panel_ctx ctx = { out, max_vertices, 0, screen_width, screen_height, m, 0.0f };

	/* Which rows to show: a window of the library centred on the selection, so
	   the highlighted entry is always visible however long the list gets. */
	int32 rows = panel_rows_that_fit(lib->count, screen_height, &m);
	int32 first = 0;
	int32 selected = state->selected_library;
	if (selected < 0) {selected = 0;}
	if (selected >= lib->count) {selected = lib->count - 1;}

	if (rows > 0 && lib->count > rows) {
		first = selected - rows / 2;
		if (first < 0) {first = 0;}
		if (first > lib->count - rows) {first = lib->count - rows;}
	}

	char labels[panel_max_rows][64];
	for (int32 i = 0; i < rows; ++i) {
		snprintf(labels[i], sizeof labels[i], "%s", lib->entries[first + i].name);
	}

	const char *footer_a = panel_hint_lines;
	const char *footer_b = footer_a + strlen(footer_a) + 1;

	real32 inner_w = m.swatch + m.gap + m.char_w * (real32)panel_name_columns + 2.0f * m.pad;
	real32 panel_w = inner_w;
	real32 footer_w = (real32)panel_text_width(footer_a, &m);
	if (inner_w < footer_w) {panel_w = footer_w;}
	panel_w += 2.0f * m.pad;

	/* The key hints are long and they are what makes the panel wide: at 3x the
	   37 character hint line is 444 pixels on its own. Capping the width and
	   truncating the hints keeps the panel a sensible size on a wide window,
	   where without this it sprawls to 816 pixels and covers a third of the
	   screen. The hints are still fully readable at smaller window sizes,
	   where the cap does not bind. */
	if (panel_w > (real32)panel_max_width_px) {
		panel_w = (real32)panel_max_width_px;
	}

	real32 title_h = m.char_h + m.gap;
	real32 panel_h = 2.0f * m.pad
	                + title_h
	                + m.gap
	                + rows * m.row_h
	                + m.gap
	                + 2.0f * m.row_h          /* selection summary */
	                + m.gap
	                + 2.0f * m.row_h;         /* key hints */

	/* Top-left corner: the panel grows down and right from here, which is what
	   every offset below assumes. */
	real32 panel_x = m.pad;
	real32 panel_y = m.pad;

	/* Backstop only. rows was already chosen to fit, so this should not fire;
	   if it ever does the panel shrinks rather than drawing off screen. */
	if (panel_h > (real32)screen_height - m.pad) {
		panel_h = (real32)screen_height - m.pad;
	}
	if (panel_w > (real32)screen_width - m.pad) {
		panel_w = (real32)screen_width - m.pad;
	}

	/* Text stops just inside the right border. */
	ctx.right_edge = panel_x + panel_w - m.pad;

	/* ---- background ---- */
	panel_quad(&ctx, panel_x, panel_y, panel_w, panel_h, col_bg_r, col_bg_g, col_bg_b);
	panel_outline(&ctx, panel_x, panel_y, panel_w, panel_h);

	real32 y = panel_y + m.pad;

	/* ---- title ---- */
	panel_text(&ctx, panel_x + m.pad, y, "OBJECTS", col_fg_r, col_fg_g, col_fg_b);
	y += title_h + m.gap;

	/* ---- library rows ---- */
	for (int32 i = 0; i < rows; ++i) {
		int32 index = first + i;
		const object_def *d = &lib->entries[index];
		bool is_selected = (index == selected);

		real32 inset = m.gap * 0.5f;
		real32 row_x = panel_x + inset;
		real32 row_y = y + (real32)i * m.row_h;

		if (is_selected) {
			panel_quad(&ctx, row_x, row_y, panel_w - inset * 2.0f, m.row_h,
			           col_sel_r, col_sel_g, col_sel_b);
		}

		/* the swatch is the library colour, which is the only preview there is
		   until textures reach the GPU */
		real32 sw_x = row_x + m.gap;
		real32 sw_y = row_y + (m.row_h - m.swatch) * 0.5f;
		panel_quad(&ctx, sw_x, sw_y, m.swatch, m.swatch, d->r, d->g, d->b);
		panel_outline(&ctx, sw_x, sw_y, m.swatch, m.swatch);

		/* centred on the row rather than pinned to the top, so a taller row
		   still reads as a single line */
		real32 text_y = row_y + (m.row_h - m.char_h) * 0.5f;
		panel_text(&ctx, sw_x + m.swatch + m.gap, text_y, labels[i],
		           is_selected ? col_fg_r : col_dim_r,
		           is_selected ? col_fg_g : col_dim_g,
		           is_selected ? col_fg_b : col_dim_b);
	}

	/* A scroll hint, so a library longer than the window does not look
	   truncated without explanation. */
	if (lib->count > rows) {
		char more[32];
		snprintf(more, sizeof more, "+%d MORE", lib->count - rows);
		panel_text(&ctx,
		           ctx.right_edge - (real32)panel_text_width(more, &m),
		           y - m.gap, more, col_dim_r, col_dim_g, col_dim_b);
	}

	y += rows * m.row_h + m.gap;

	/* ---- selection summary ---- */
	char line1[96];
	if (state->selected_object >= 0 && state->selected_object < world->count
	    && world->items[state->selected_object].used) {
		const object_instance *it = &world->items[state->selected_object];
		const object_def *d = &lib->entries[it->library_index];
		snprintf(line1, sizeof line1, "SEL %s  SIZE %.2f",
		         d->name, (double)it->scale);
	} else {
		snprintf(line1, sizeof line1, "SEL NONE");
	}
	panel_text(&ctx, panel_x + m.pad, y, line1, col_fg_r, col_fg_g, col_fg_b);

	char line2[96];
	snprintf(line2, sizeof line2, "OBJECTS %d / %d",
	         state->object_count, world->count);
	panel_text(&ctx, panel_x + m.pad, y + m.row_h, line2,
	           col_dim_r, col_dim_g, col_dim_b);

	y += 2.0f * m.row_h + m.gap;

	/* ---- key hints ---- */
	panel_text(&ctx, panel_x + m.pad, y, footer_a, col_dim_r, col_dim_g, col_dim_b);
	panel_text(&ctx, panel_x + m.pad, y + m.row_h, footer_b,
	           col_dim_r, col_dim_g, col_dim_b);

	return ctx.written;
}