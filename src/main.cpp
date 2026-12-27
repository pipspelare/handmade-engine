#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <stdbool.h>
#include <time.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xos.h>
#include <X11/keysym.h>
#include <unistd.h> // sleep
#include <math.h>
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <x86intrin.h> // __rdtsc()
/* The engine is not a single translation unit any more. These three are
   linked alongside main.cpp by build.sh and dev-build.sh, and by tests/run.sh
   for the headless suites. If a build ever forgets them the failure is a wall
   of undefined references at link time, which is exactly what happened when
   dev-build.sh was left compiling main.cpp alone after creation mode landed.
   Listing them here means the next person to split a module out has to update
   three scripts, and this comment is where they will look. */
#include "objects.h"
#include "place_build.h"
#include "panel.h"
#include "texture.h"

#include "types.h"
#include "performance_counter.h"
#include "vector-engine-implementation.h"
#include "vulkan_renderer.h"

#define internal static
#define global_variable static
#define local_persist static
#define bytes_per_pixel 4
#define frames_per_buffer 1024
#define amplitude 16000.0 / 5.0

#define DEBUG

/* STEP 1:: fixed timestep */
#define update_hz 60
#define target_update_seconds (1.0f / (real32)update_hz)

/* never simulate more than this much wall time in one frame, otherwise a
   long stall (window drag, breakpoint) triggers a death spiral of catch-up */
#define max_accumulated_seconds 0.25f
#define max_updates_per_frame 5

global_variable bool is_running = true;
/* --freeze pins the camera to a known state and ignores input, so the two
   renderers can be compared deterministically */
global_variable bool freeze_camera = false;
global_variable bool is_fullscreen = false;
global_variable const char *welcome_string = "WINDOW NAME";

typedef struct {
	Display *display;
	Window window;
	GC gc;
	Visual *visual;
	XImage *image;
	uint8 *pixels;
	int screen;
	int width, height;
	int depth;

} display_image;

typedef struct {
	XImage *image;
	uint8* pixels;
	float *depth;		// STEP 4:: ready for a depth buffer
	int width, height;

	/* Which memory byte holds which channel. A 32bpp XImage follows the
	   visual's masks, and on this display byte 0 is BLUE, not red. Writing
	   R,G,B blindly shows a colour swapped image, so it is detected once
	   from the masks rather than assumed. */
	int byte_r, byte_g, byte_b;

} source_image;

/* One queued request to play a tone. The game thread pushes these and never
   blocks; the audio thread pulls them and mixes them into the stream. */
typedef struct {
	real32 frequency;
	uint32 frames;
} tone_request;

/* The tone currently being mixed out, held by the audio thread. */
typedef struct {
	bool    playing;
	real32  frequency;
	real32  phase;
	uint32  frames_left;
	uint32  frames_total;
} tone_playing;

#define tone_queue_length 16

typedef struct {
	snd_pcm_t *pcm;
	snd_pcm_hw_params_t *parameters;
	snd_pcm_sw_params_t *sw_parameters;
	snd_pcm_format_t format;
	snd_pcm_access_t access;
	uint32 rate = 48000;
	int channels;
	real32 last_phase;
	long dbg_writes = 0;	/* audio: how many buffers the feeder has written */

	/* A feeder thread keeps the PCM fed with silence for the whole time the
	   engine runs. Stopping and restarting writes is what clicks: ALSA plays
	   out the buffer, runs dry, and the gap between draining and the next
	   write is heard as a pop. */
	pthread_t       thread;
	bool            thread_started;
	volatile bool   stop;
	pthread_mutex_t lock;
	tone_request    queue[tone_queue_length];
	int             queue_head;
	int             queue_tail;
	uint32          queue_dropped;
	tone_playing    active;

} alsa_stream;

/* STEP 2:: input as state, not events */
typedef enum {
	key_escape,
	key_f11,
	key_up, key_down, key_left, key_right,
	key_space, key_c, key_q, key_e,
	key_look_up, key_look_down, key_mouse_toggle,
	key_shift,

	/* walking. The arrows used to drive this and no longer do: WASD is the
	   movement cluster now, which leaves the arrows free for the panel. */
	key_w, key_a, key_s, key_d,

	/* creation mode.
	   NOTE: F is NOT in this table. F is handled directly in the X event loop
	   as the fly mode toggle, and binding it here as well meant one keypress
	   both entered creation mode and toggled flight. Creation mode suspends all
	   movement, so the result was that F appeared to break flying. Same story
	   for P, which toggles the 2D pattern experiment in the event loop.
	   F1 was free, so it is the creation mode key instead. */
	key_f1, key_g, key_x, key_b,
	key_minus, key_equals,
	key_bracket_left, key_bracket_right,
	key_comma, key_period, key_semicolon, key_apostrophe,
	key_slash, key_backslash, key_tint_reset,

	key_1, key_2, key_3, key_4, key_5, key_6, key_7, key_8,
	key_count
} input_key;

typedef struct {
	bool is_down[key_count];	// currently held
	bool pressed[key_count];	// went down since last update
	bool released[key_count];	// went up since last update

	/* Mouse look, accumulated in radians between updates and consumed by the
	   simulation. Held outside the key table because a mouse reports
	   relative motion, not a key that is down or up. */
	real32 look_yaw;		// + turns left, matching angle_yaw
	real32 look_pitch;		// + looks down, matching angle_pitch
} input_state;

internal const KeySym key_table[key_count] = {
	XK_Escape, XK_F11,

	XK_Up, XK_Down, XK_Left, XK_Right,
	XK_space, XK_c, XK_q, XK_e,
	XK_r, XK_v, XK_m,
	XK_Shift_L,

	/* walking */
	XK_w, XK_a, XK_s, XK_d,

	/* creation mode. F and P are absent on purpose, see the enum. */
	XK_F1, XK_g, XK_x, XK_b,
	XK_minus, XK_equal,
	XK_bracketleft, XK_bracketright,
	XK_comma, XK_period, XK_semicolon, XK_apostrophe,
	XK_slash, XK_backslash, XK_t,

	/* NOTE: key_t would collide with the key_t typedef from <sys/types.h>, so
	   the enum entry is key_tint_reset even though the keysym stays XK_t. */

	XK_1, XK_2, XK_3, XK_4, XK_5, XK_6, XK_7, XK_8,
};

/* WASD moves the character. The arrows do not, and are reserved: they drive
   the creation mode panel while editing and are otherwise free.
   What differs between these modes is whether the character is pinned to the
   game surface or can leave it. */
typedef enum {
	move_grounded,	/* WASD slides along the ground plane, height is fixed */
	move_fly		/* god mode: WASD plus space/c in all three axes */
} move_mode;

global_variable move_mode player_mode = move_grounded;

/* the ground plane is y = 0, so this is the camera height when walking */
#define ground_eye_height 1.7f

/* STEP 3:: game state, separate from rendering */
typedef struct {
	real32 player_x, player_y, player_z;
	real32 angle_yaw, angle_pitch;
	uint32 update_count;

	/* Half angle tangents of the view cone, kept in step with the projection
	   the renderer actually uses (2*atan(half_height/focal_length) vertically,
	   widened by the aspect ratio horizontally). build_scene needs these to
	   work out which chunks can possibly be on screen, and they have to match
	   the real projection or culling would throw away visible geometry. Zero
	   means "unknown", which disables culling entirely. */
	real32 view_tan_v, view_tan_h;

	/* Frustum culling is on in the real engine. Tests that measure the shape
	   of the world rather than what is on screen turn it off, because they
	   probe headings that the camera is not pointing at. */
	int cull_enabled;
} game_state;

/* Find the lowest set bit of a channel mask, which gives the byte that
   channel occupies within a 32bpp pixel. */
static int mask_byte_index(unsigned long mask) {
	if (mask == 0) {return 0;}
	int shift = 0;
	while ((mask & 1UL) == 0) {mask >>= 1; shift++;}
	return shift / 8;
}

static void detect_channel_order(XImage *image, int *byte_r, int *byte_g, int *byte_b) {

	*byte_r = mask_byte_index(image->red_mask);
	*byte_g = mask_byte_index(image->green_mask);
	*byte_b = mask_byte_index(image->blue_mask);

	fprintf(stderr, "channel order: r=%d g=%d b=%d (masks 0x%lx/0x%lx/0x%lx)\n",
	        *byte_r, *byte_g, *byte_b,
	        image->red_mask, image->green_mask, image->blue_mask);
}

internal void put_rgb(uint8 *pixel, int byte_r, int byte_g, int byte_b,
                      uint8 r, uint8 g, uint8 b) {
	pixel[byte_r] = r;
	pixel[byte_g] = g;
	pixel[byte_b] = b;
}

internal bool create_source_image(source_image *source,
				  display_image *display,
				  int initial_width,
				  int initial_height,
				  int SCREEN_WIDTH,
				  int SCREEN_HEIGHT) { 

	int pitch = SCREEN_WIDTH * bytes_per_pixel;
	size_t allocation_size = (size_t)SCREEN_HEIGHT * (size_t)SCREEN_WIDTH * bytes_per_pixel; 

	source->pixels = (uint8*)malloc(allocation_size);
	source->depth = (float*)malloc((size_t)SCREEN_WIDTH * (size_t)SCREEN_HEIGHT * sizeof(float));
	if (!source->pixels || !source->depth) {return false;}

	source->width = initial_width;
	source->height = initial_height;
	
	source->image = XCreateImage(display->display, display->visual, display->depth, 
				     ZPixmap, 0, (char*)source->pixels, 
				     initial_width, initial_height, 32, pitch);
	if (source->image) {
		detect_channel_order(source->image, &source->byte_r,
		                     &source->byte_g, &source->byte_b);
		return true;
	}
	return false;
}

internal void render_source(source_image *source, int XOffSet, int YOffSet) {

	if (!source->image) {return;}

	for (int y = 0; y < source->height; ++y) {
		for (int x = 0; x < source->width; ++x) {

			int idx = y * source->image->bytes_per_line + x * bytes_per_pixel;

			// uint8 blue = sqrt(sin(x)*source->height) - sqrt(sin(y)*source->height) + XOffSet;
			// uint8 back = (cos(x)*source->height) + (cos(y)*source->height) - sqrt(x*y) - XOffSet;
			// uint8 red = (sqrt(y-x*sin(x)*XOffSet) + sin(cos(XOffSet*y)) + XOffSet*10) + sqrt(x*x - y*y);
			// uint8 woosh = log(cbrt(x*y)-cbrt(x^y)) / sin(x^y)+(int)cos(XOffSet) + 2*XOffSet;

			put_rgb(source->pixels + idx, source->byte_r, source->byte_g, source->byte_b,
			        0, 0, pow(1.01, x^(int)atan(y)) + XOffSet);
			source->pixels[idx + 3] = 0;	

		}
	}
}

internal void main_loop_render(source_image *source, display_image *display, int XOffset, int YOffSet) {

	if (!source->image || !display->image) return;

	for (int y = 0; y < display->height; ++y) {
		int src_y = (y * source->height) / display->height;
		uint8 *dst_row = display->pixels + y * display->image->bytes_per_line;
		uint8 *src_row = source->pixels + src_y * source->image->bytes_per_line;

		for (int x = 0; x < display->width; ++x) {
			int src_x = (x * source->width) / display->width;
			uint8 *src = src_row + src_x * bytes_per_pixel;
			uint8 *dst = dst_row + x * bytes_per_pixel;

			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
			dst[3] = src[3];
		}
	}

	XPutImage(display->display, display->window,
		  display->gc, display->image,
		  0, 0, 0, 0, display->width,
		  display->height);
}

internal void scale_destination_image(display_image *display, int new_width, int new_height) {

	int new_pitch = new_width * bytes_per_pixel;

	uint8 *new_pixels = (uint8*)malloc((size_t)new_pitch * new_height);
	if (!new_pixels) {return;}

	if (display->image) {
		display->image->data = NULL;
		XDestroyImage(display->image);
	}
	free(display->pixels);

	display->pixels = new_pixels;
	display->width = new_width;
	display->height = new_height;

	display->image = XCreateImage(display->display, display->visual,
				      display->depth, ZPixmap,
				      0, (char *)display->pixels,
				      new_width, new_height, 32, new_pitch);
}

internal int init_sound(alsa_stream *sound) {

	int rc;
	int dir = 0;

	sound->rate = 96000;
	sound->channels = 2;
	sound->format = SND_PCM_FORMAT_S16_LE;
	sound->access = SND_PCM_ACCESS_RW_INTERLEAVED;
	sound->last_phase = 0.0f;

	rc = snd_pcm_open(&sound->pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);

	if (rc < 0) {
		fprintf(stderr, "Cannot open device: %s\n", snd_strerror(rc));
		return rc;
	}

	snd_pcm_hw_params_alloca(&sound->parameters);
	snd_pcm_sw_params_alloca(&sound->sw_parameters);

	rc = snd_pcm_hw_params_any(sound->pcm, sound->parameters);
	if (rc < 0) return rc;
	rc = snd_pcm_hw_params_set_access(sound->pcm, sound->parameters, sound->access);
	if (rc < 0) return rc;
	rc = snd_pcm_hw_params_set_format(sound->pcm, sound->parameters, sound->format);
	if (rc < 0) return rc;
	rc = snd_pcm_hw_params_set_channels(sound->pcm, sound->parameters, sound->channels);
	if (rc < 0) return rc;
	rc = snd_pcm_hw_params_set_rate_near(sound->pcm, sound->parameters, &sound->rate, &dir);
	if (rc < 0) return rc;
	/* Bound the ALSA buffer.

	   Left at its default, the PulseAudio plugin accepts writes far faster
	   than real time. The feeder then runs several seconds ahead of the
	   playback head and everything it queues is heard seconds late: a tone
	   pressed at wall time 4s was written at stream time 15s, so the number
	   keys looked dead because the note was still eleven seconds away in the
	   buffer.

	   Capping the buffer makes writei block once it is full. That
	   backpressure is what keeps the stream at real time and the latency
	   small. frames_per_buffer is 1024, so 8 of them is about 85ms at 96kHz. */
	snd_pcm_uframes_t buffer_frames = (snd_pcm_uframes_t)frames_per_buffer * 8;
	rc = snd_pcm_hw_params_set_buffer_size_near(sound->pcm, sound->parameters,
	                                             &buffer_frames);
	if (rc < 0) return rc;

	rc = snd_pcm_hw_params(sound->pcm, sound->parameters);
	if (rc < 0) return rc;

	/* Start only once the buffer is full. Otherwise playback begins before
	   there is anything to play, and the gap is heard as a click. This goes
	   through sw params because this alsa-lib does not expose the hw params
	   setter for it. */
	rc = snd_pcm_sw_params_current(sound->pcm, sound->sw_parameters);
	if (rc >= 0) {
		rc = snd_pcm_sw_params_set_start_threshold(sound->pcm, sound->sw_parameters,
		                                           buffer_frames);
	}
	if (rc >= 0) {rc = snd_pcm_sw_params(sound->pcm, sound->sw_parameters);}

	rc = snd_pcm_prepare(sound->pcm);
	if (rc < 0) return rc;

	return 0;
}

/* The sound buffer is refilled with silence continuously for as long as the
   engine runs, and tones are mixed into it. This is what the old comment
   here asked for and never got.

   Two separate things were clicking:

     1. Between sounds. Nothing was written at all, so the buffer drained and
        the hardware ran dry. That gap is audible as a pop, and it is why the
        engine clicked constantly rather than only on the notes.

     2. On the notes themselves. Each tone started and ended at full
        amplitude, so the waveform jumped from silence to a sample and back
        again. Every note had a click baked into both ends.

   The first is fixed by never letting the buffer run dry. The second by the
   attack and release ramp below, which fades each note in and out over a few
   milliseconds. */

#define tone_fade_ms 5.0f

static void tone_start_next(alsa_stream *sound) {

	if (sound->active.playing) {return;}

	pthread_mutex_lock(&sound->lock);
	if (sound->queue_tail == sound->queue_head) {
		pthread_mutex_unlock(&sound->lock);
		return;
	}

	tone_request req = sound->queue[sound->queue_head];
	sound->queue_head = (sound->queue_head + 1) % tone_queue_length;
	pthread_mutex_unlock(&sound->lock);

	sound->active.playing     = true;
	sound->active.frequency   = req.frequency;
	sound->active.phase       = sound->last_phase;
	sound->active.frames_left = req.frames;
	sound->active.frames_total= req.frames;
}

/* Fill one buffer with silence, mixing in the current tone if there is one. */
static void tone_render(alsa_stream *sound, int16 *buffer, int frames) {

	tone_start_next(sound);

	real32 phase_step_scale = (real32)(2.0 * M_PI) / (real32)sound->rate;
	uint32 fade_frames = (uint32)((sound->rate * (uint32)tone_fade_ms) / 1000);
	if (fade_frames == 0) {fade_frames = 1;}

	for (int i = 0; i < frames; ++i) {
		real32 sample = 0.0f;

		if (sound->active.playing) {
			real32 env = 1.0f;
			uint32 played = sound->active.frames_total - sound->active.frames_left;

			if (played < fade_frames)          {env = (real32)played / (real32)fade_frames;}
			if (sound->active.frames_left < fade_frames) {
				real32 r = (real32)sound->active.frames_left / (real32)fade_frames;
				if (r < env) {env = r;}
			}
			if (env < 0.0f) {env = 0.0f;}

			sample = (real32)sin(sound->active.phase) * amplitude * env;

			sound->active.phase += sound->active.frequency * phase_step_scale;
			if (sound->active.phase >= 2.0 * M_PI) {
				sound->active.phase -= 2.0 * M_PI;
			}

			sound->active.frames_left--;
			if (sound->active.frames_left == 0) {
				sound->last_phase = sound->active.phase;
				sound->active.playing = false;
			}
		}

		int16 out = (int16)sample;
		for (int ch = 0; ch < sound->channels; ++ch) {
			buffer[i * sound->channels + ch] = out;
		}
	}
}

/* The feeder thread. It never stops writing, so the buffer never runs dry. */
static void *sound_feed_thread(void *arg) {

	alsa_stream *sound = (alsa_stream *)arg;
	int16 buffer[frames_per_buffer * sound->channels];

	while (!sound->stop) {
		tone_render(sound, buffer, frames_per_buffer);

		sound->dbg_writes++;
		snd_pcm_sframes_t written = snd_pcm_writei(sound->pcm, buffer, frames_per_buffer);
		if (written < 0) {
			written = snd_pcm_recover(sound->pcm, (int32)written, 0);
			if (written < 0) {
				/* unrecoverable: drop out rather than spin on a dead handle */
				break;
			}
		}
	}

	return NULL;
}

static int sound_start_thread(alsa_stream *sound) {

	sound->stop = false;

	if (pthread_mutex_init(&sound->lock, NULL) != 0) {return -1;}

	if (pthread_create(&sound->thread, NULL, sound_feed_thread, sound) != 0) {
		pthread_mutex_destroy(&sound->lock);
		return -1;
	}

	sound->thread_started = true;
	return 0;
}

void shutdown_sound(alsa_stream *sound) {

	if (!sound) {return;}

	if (sound->thread_started) {
		sound->stop = true;
		pthread_join(sound->thread, NULL);
		sound->thread_started = false;
		pthread_mutex_destroy(&sound->lock);
	}

	if (sound->pcm) {
		/* Do NOT snd_pcm_drain here. Drain blocks until the device has played
		   everything queued, and through the PulseAudio plugin it blocked
		   forever: the main thread sat in pa_threaded_mainloop_wait and the
		   engine never exited on Escape.

		   Closing without draining is fine. Whatever is still in the buffer
		   plays out on its own as the device consumes it, so a short wait is
		   all that is needed to avoid chopping a note off mid-tone. */
		struct timespec tail;
		tail.tv_sec  = 0;
		tail.tv_nsec = 40000000;	/* 40ms */
		nanosleep(&tail, NULL);

		snd_pcm_close(sound->pcm);
		sound->pcm = NULL;
	}
}

/* Queue a tone and return immediately. The game thread must never block on
   audio: this used to write every sample inline, so a note froze the frame
   for as long as it took to push it out. */
internal int32 play_sine_wave(alsa_stream *sound, real32 frequency, real32 seconds) {

	if (!sound || !sound->pcm) {return -1;}

	uint32 frames = (uint32)(seconds * (real32)sound->rate);
	if (frames == 0) {return 0;}

	pthread_mutex_lock(&sound->lock);

	int next_tail = (sound->queue_tail + 1) % tone_queue_length;
	if (next_tail == sound->queue_head) {
		/* full: drop it rather than stall the game loop */
		sound->queue_dropped++;
		pthread_mutex_unlock(&sound->lock);
		return 0;
	}

	sound->queue[sound->queue_tail].frequency = frequency;
	sound->queue[sound->queue_tail].frames    = frames;
	sound->queue_tail = next_tail;

	pthread_mutex_unlock(&sound->lock);
	return 0;
}

void startup_sound(alsa_stream *sound) {

	play_sine_wave(sound, 164.81380, 0.07);
	play_sine_wave(sound, 464.81380, 0.07);
	play_sine_wave(sound, 864.81380, 0.07);
	play_sine_wave(sound, 1000.8138, 0.07);
	play_sine_wave(sound, 1400.8138, 0.07);
}

/* Identify which key an X event refers to.
 *
 * This is deliberately NOT XLookupString. That translates an event into TEXT,
 * which is the wrong question: the engine needs to know WHICH key went down or
 * came up. XLookupString also applies the current modifier state, so with SHIFT
 * held the key W comes back as XK_W, the capital. XK_W is not in key_table, so
 * input_key_from_keysym returns -1 and the event is dropped without a sound.
 *
 * That is exactly how "hold W, tap SHIFT, and the character keeps walking after
 * W is released" happens: the release arrives, is reported as a capital W, is
 * not a key the engine knows, and is discarded. The key stays logically down
 * forever. SHIFT is not involved in any other way, which is why the input
 * state machine is entirely correct and only the X layer was at fault.
 *
 * XLookupKeysym takes an index into the keycode group instead and returns the
 * unshifted physical key, so a key is reported the same way whether or not a
 * modifier is held. Index 0 is the unshifted form, which is what a key table
 * should be built from. */
static KeySym event_keysym(XKeyEvent *key) {
	return XLookupKeysym(key, 0);
}

/* STEP 2:: helpers - events set state, update polls it
 *
 * Shift is the one key with two keysyms, and X11 reports the left and right
 * ones separately. They are matched explicitly here rather than by giving
 * shift two slots in the enum, so that holding both is the same single key and
 * the boost cannot stack. */
internal int input_key_from_keysym(KeySym keysym) {

	if (keysym == XK_Shift_L || keysym == XK_Shift_R) {return key_shift;}

	for (int i = 0; i < key_count; ++i) {
		if (key_table[i] == keysym) {
			return i;
		}
	}
	return -1;
}

internal void input_handle_event(input_state *input, KeySym keysym, bool down) {

	int k = input_key_from_keysym(keysym);
	if (k < 0) {return;}

	/* ignore auto-repeat, only record genuine transitions */
	if (input->is_down[k] == down) {return;}

	input->is_down[k] = down;
	if (down) {
		input->pressed[k] = true;
	} else {
		input->released[k] = true;
	}
}

internal bool input_is_down(const input_state *input, input_key key) {
	return input->is_down[key];
}

internal void input_clear_edges(input_state *input) {

	for (int i = 0; i < key_count; ++i) {
		input->pressed[i] = false;
		input->released[i] = false;
	}
}

/* --------------------------------------------------------- creation mode --
 *
 * Pressing F enters an editing mode where the object library becomes available
 * and the arrows stop moving the player. Movement is suspended while editing so
 * the player stays where the work is, which is the whole point of a build mode.
 *
 * The state is deliberately small: which library entry is highlighted, which
 * placed object is selected, and whether the panel is showing. Everything else
 * lives in object_world, which is tested directly.
 */

global_variable object_library editor_library;
global_variable object_world  editor_world;

/* -1 means "nothing selected". */
global_variable int32 editor_selected_library = 0;
global_variable int32 editor_selected_object  = -1;
global_variable bool  editor_active = false;
global_variable bool  editor_panel_visible = false;

#define editor_pick_range 8.0f

/* Provided by the bridge section further down, which sits next to the scene
   array. Declared here because editor_enter runs before that definition. */
void place_bind_library(const object_library *lib);

static void editor_place_selected(void) {
	v3 at = place_ground_ahead(place_reach);
	int32 idx = object_world_place(&editor_world, &editor_library,
	                               editor_selected_library, at.x, at.z);
	if (idx >= 0) {
		editor_selected_object = idx;
		fprintf(stderr, "placed %s at %.1f %.1f\n",
		        editor_library.entries[editor_selected_library].name, at.x, at.z);
	} else {
		fprintf(stderr, "cannot place: object limit reached\n");
	}
}

static void editor_delete_selected(void) {
	if (editor_selected_object < 0) {return;}
	object_world_remove(&editor_world, editor_selected_object);
	editor_selected_object = -1;
}

static void editor_pick_nearest(void) {
	editor_selected_object = object_world_pick(&editor_world,
	                                            place_player_x(), place_player_z(),
	                                            editor_pick_range, -1);
}

static void editor_enter(void) {
	editor_active = true;
	editor_panel_visible = true;
	if (editor_library.count == 0) {object_library_defaults(&editor_library);}
	if (editor_selected_library >= editor_library.count) {editor_selected_library = 0;}
	place_bind_library(&editor_library);
}

static void editor_exit(void) {
	editor_active = false;
	editor_panel_visible = false;
	editor_selected_object = -1;
}

/* Called every simulation step. Reads held keys and edges so the same bindings
   work for tapping and holding. */
static void editor_update(input_state *input) {

	if (input->pressed[key_f1]) {
		if (editor_active) {editor_exit();} else {editor_enter();}
		return;
	}
	if (!editor_active) {return;}

	/* The arrows drive the panel while editing, which is what they are for now
	   that WASD has taken over walking. Up and down move the library
	   selection, left and right step the selected object's scale, so the
	   whole editor can be driven without a mouse. */
	if (input->pressed[key_up]) {
		if (editor_library.count > 0) {
			editor_selected_library =
				(editor_selected_library + editor_library.count - 1) % editor_library.count;
			editor_selected_object = -1;
		}
	}
	if (input->pressed[key_down]) {
		if (editor_library.count > 0) {
			editor_selected_library = (editor_selected_library + 1) % editor_library.count;
			editor_selected_object = -1;
		}
	}

	/* Number keys pick a library entry directly, which is faster once there
	   are more than a handful of entries. */
	for (int i = 0; i < 5; ++i) {
		if (input->pressed[key_1 + i] && i < editor_library.count) {
			editor_selected_library = i;
			editor_selected_object = -1;
		}
	}

	if (input->pressed[key_g]) {editor_place_selected();}
	if (input->pressed[key_x]) {editor_pick_nearest();}
	if (input->pressed[key_b]) {editor_delete_selected();}

	if (editor_selected_object >= 0) {
		object_instance *it = &editor_world.items[editor_selected_object];
		if (!it->used) {
			editor_selected_object = -1;
		} else {
			if (input_is_down(input, key_minus)) {place_edit_scale(it, -place_scale_step);}
			if (input_is_down(input, key_equals)) {place_edit_scale(it, place_scale_step);}
			if (input_is_down(input, key_bracket_left)) {place_edit_rotate(it, -place_rotate_step);}
			if (input_is_down(input, key_bracket_right)) {place_edit_rotate(it, place_rotate_step);}
			if (input_is_down(input, key_comma)) {place_edit_tint(it, 0, -place_tint_step);}
			if (input_is_down(input, key_period)) {place_edit_tint(it, 0, place_tint_step);}
			if (input_is_down(input, key_semicolon)) {place_edit_tint(it, 1, -place_tint_step);}
			if (input_is_down(input, key_apostrophe)) {place_edit_tint(it, 1, place_tint_step);}
			if (input_is_down(input, key_slash)) {place_edit_tint(it, 2, -place_tint_step);}
			if (input_is_down(input, key_backslash)) {place_edit_tint(it, 2, place_tint_step);}
			if (input->pressed[key_tint_reset]) {place_edit_clear_tint(it);}
		}
	}
}

/* STEP 3:: simulation, runs at a fixed rate and never touches rendering */
internal void update_game(game_state *game, input_state *input, alsa_stream *sound, real32 dt) {

	if (freeze_camera) {
		/* deterministic state for comparing the two renderers */
		game->player_x = 0.0f;
		game->player_y = 1.7f;
		game->player_z = 6.0f;
		game->angle_yaw = 0.0f;
		game->angle_pitch = 0.0f;
		game->update_count++;
		return;
	}

	/* Yaw is a rotation rate, separate from the translation rate below.
	   Looking around is a small frequent correction, and sharing one rate made
	   left/right feel twitchy. */
	const real32 yaw_speed = 1.1f;   /* radians/sec, ~63 deg/sec */
	const real32 move_speed = 6.0f;

	/* Holding shift runs. One rate, applied to the same speed everywhere the
	   arrows are read, so walking, strafing and flying all speed up together
	   and the relative feel of the controls is unchanged.

	   Both shift keys map to one entry, so left and right shift behave
	   identically. Only one key bit is set, and input_handle_event ignores an
	   auto-repeat when the bit is already down, so holding both does not
	   double the boost.

	   This is deliberately not smoothed. A ramp reads as weight and has to be
	   tuned against the movement code; a flat multiplier is predictable and
	   can be undone by changing one number. */
	const real32 run_multiplier = 2.5f;
	real32 speed = move_speed;
	if (input_is_down(input, key_shift)) {speed *= run_multiplier;}

	/* MOVEMENT IS WASD, and it follows the view.
	   Turning with Q or E has to change which way you walk: press W after
	   turning and you go the way you are now looking. These used to be fixed
	   world axes instead, so W always walked world -Z no matter where you
	   looked, which meant W walked sideways or backwards after a turn.

	   The basis comes from the same yaw convention world_to_view uses, so WASD
	   and the camera can never disagree about which way is forward:

	     forward = (-sin(yaw), -cos(yaw))   at yaw 0 that is world -Z
	     right   = ( cos(yaw), -sin(yaw))   at yaw 0 that is world +X

	   These were derived by solving world_to_view for the world direction
	   that lands on view -Z, and checked against the camera facing table. */
	real32 forward_amount = 0.0f;
	real32 strafe_amount  = 0.0f;

	/* While editing, the player stays put so the work under construction
	   does not slide away. The arrows are given to the panel in that mode. */
	bool wasd_moves_player = !editor_active;

	if (wasd_moves_player) {
		if (input_is_down(input, key_w))     {forward_amount += 1.0f;}
		if (input_is_down(input, key_s))     {forward_amount -= 1.0f;}
		if (input_is_down(input, key_d))     {strafe_amount  += 1.0f;}
		if (input_is_down(input, key_a))     {strafe_amount  -= 1.0f;}
	}

	if (forward_amount != 0.0f || strafe_amount != 0.0f) {
		/* normalised, so a diagonal is not faster than a single axis */
		real32 len = sqrtf(forward_amount*forward_amount + strafe_amount*strafe_amount);
		real32 f = forward_amount / len;
		real32 s = strafe_amount  / len;

		real32 sy = sinf(game->angle_yaw);
		real32 cy = cosf(game->angle_yaw);

		game->player_x += (-sy * f + cy * s) * speed * dt;
		game->player_z += (-cy * f - sy * s) * speed * dt;
	}

	/* Only the fly mode can leave the surface. In grounded mode the height
	   is pinned, so the arrows can only slide along the ground. Height is
	   space and c, not the up and down arrows: those steer, the same as in
	   grounded mode, so turning works identically in both. */
	if (!editor_active) {
		if (player_mode == move_fly) {
			if (input_is_down(input, key_space)) {game->player_y += speed * dt;}
			if (input_is_down(input, key_c))     {game->player_y -= speed * dt;}
		} else {
			game->player_y = ground_eye_height;
		}
	}

	/* Mouse look: the same two rotations as Q/E and R/V, from relative
	   pointer motion instead of held keys. Applied before the pitch clamp
	   below so a large flick cannot push the camera past the limit. */
	game->angle_yaw   += input->look_yaw;
	game->angle_pitch += input->look_pitch;
	input->look_yaw    = 0.0f;
	input->look_pitch  = 0.0f;

	/* Rotation: yaw positive turns LEFT, verified against world_to_view. */
	if (input_is_down(input, key_q)) {game->angle_yaw += yaw_speed * dt;}
	if (input_is_down(input, key_e)) {game->angle_yaw -= yaw_speed * dt;}

	/* Pitch is the only way to look up or down. Without it the camera can
	   only yaw, so the ground directly under the character and anything
	   above the horizon can never be seen.

	   Sign, measured rather than assumed: as pitch rises, ground points move
	   UP the screen, which means the horizon rises, which means the camera
	   tilted DOWN. So looking down is a positive pitch, and the sky anchor
	   (horizon_y = half_h - focal*tan(pitch)) follows the same convention. */
	if (input_is_down(input, key_look_up))   {game->angle_pitch -= yaw_speed * dt;}
	if (input_is_down(input, key_look_down)) {game->angle_pitch += yaw_speed * dt;}

	/* keep the camera from flipping over the poles, and stop well short of
	   straight up or down, which is disorienting to fly through */
	const real32 pitch_limit = 1.0f;
	if (game->angle_pitch >  pitch_limit) {game->angle_pitch =  pitch_limit;}
	if (game->angle_pitch < -pitch_limit) {game->angle_pitch = -pitch_limit;}

	if (input->pressed[key_1]) {play_sine_wave(sound, 261.6256, 0.09);}
	if (input->pressed[key_2]) {play_sine_wave(sound, 293.6648, 0.09);}
	if (input->pressed[key_3]) {play_sine_wave(sound, 329.6276, 0.09);}
	if (input->pressed[key_4]) {play_sine_wave(sound, 349.2282, 0.09);}
	if (input->pressed[key_5]) {play_sine_wave(sound, 391.9954, 0.09);}
	if (input->pressed[key_6]) {play_sine_wave(sound, 440.0000, 0.09);}
	if (input->pressed[key_7]) {play_sine_wave(sound, 493.8833, 0.09);}
	if (input->pressed[key_8]) {play_sine_wave(sound, 523.2511, 0.09);}

	if (input->pressed[key_escape]) {is_running = false;}

	/* Creation mode reads the same input struct as the rest of the
	   simulation, so it has to run before the edges are cleared. */
	editor_update(input);

	game->update_count++;
}

/* STEP 4:: 3D
   Plain C types on purpose. The vec3 in vector-engine-implementation.h is
   C++ and the brief is to avoid C++ features, so the engine has its own.
   v3 and the arithmetic on it now live in vec.h, because place_build.c needs
   the same operations and two copies could drift apart. */

#include "vec.h"

#define near_plane 0.05f
#define far_plane  1000.0f
#define focal_length 700.0f

/* sky/fog. The fog target is the horizon colour, which is what makes the
   ground plane meet the sky without a visible seam. */
#define sky_top_r      20.0f
#define sky_top_g      30.0f
#define sky_top_b      60.0f
#define sky_horizon_r  70.0f
#define sky_horizon_g 100.0f
#define sky_horizon_b 155.0f

/* Fog has to COMPLETE before the nearest edge of the loaded world, otherwise
   the character sees a different amount of space depending on which way it
   looks. The chunk grid is centred on the chunk the character is standing in,
   not on the character, so the guaranteed minimum reach in every direction is
   exactly scene_chunk_size * scene_chunks_radius and the reach varies between
   that and one chunk more.

   Distances are 5x what they were: fog used to finish at 46 with a guaranteed
   reach of 64. It now finishes at 320 with a guaranteed reach of 352. The
   margin is deliberately kept generous (32 units, one chunk) rather than
   scaling 46 by exactly 5 and leaving the same thin ratio, because the cost of
   getting this wrong is the world edge appearing in some directions and not
   others. */
#define fog_near 150.0f
#define fog_far  320.0f

/* Horizon sharpness.
 *
 * A linear fog ramp makes everything near the horizon mush into one colour,
 * which is what "blurred horizon" looked like. The ramp is linear up to
 * fog_near and then compressed into the last stretch, so the far world stays
 * legible for most of the view distance and only the last stretch washes out.
 *
 * The tail uses a square, because squaring a 0..1 ramp pushes low values down
 * and leaves high ones near 1: the fade stays weak for most of the range and
 * then closes quickly at the very end. That is what keeps the boundary hidden
 * while leaving everything in front of it readable.
 *
 * fog_far is 320 rather than the 230 used before, which is what lets the world
 * stretch that far. It sits inside the minimum reach the chunk grid guarantees
 * in every direction, so the edge cannot show. */
static real32 fog_amount(real32 distance) {
	real32 fog;
	if (distance <= fog_near) {
		fog = 0.0f;
	} else {
		real32 t = (distance - fog_near) / (fog_far - fog_near);
		if (t < 0.0f) {t = 0.0f;}
		if (t > 1.0f) {t = 1.0f;}
		fog = t * t;
	}
	return fog;
}

/* v3_make, v3_sub, v3_cross, v3_dot and v3_normalize now live in vec.h so
   place_build.c shares one definition rather than keeping its own copy. */

/* world space -> camera space. At yaw 0 the camera looks down -Z, which is
   what main_loop_render's -focal/depth projection below assumes. */
internal v3 world_to_view(v3 world, game_state *game) {

	v3 rel = v3_sub(world, v3_make(game->player_x, game->player_y, game->player_z));

	real32 cy = cosf(game->angle_yaw),   sy = sinf(game->angle_yaw);
	v3 yaw = v3_make(rel.x*cy - rel.z*sy, rel.y, rel.x*sy + rel.z*cy);

	real32 cp = cosf(game->angle_pitch), sp = sinf(game->angle_pitch);
	return v3_make(yaw.x, yaw.y*cp - yaw.z*sp, yaw.y*sp + yaw.z*cp);
}

/* Sutherland-Hodgman against the single near plane. Points behind the camera
   must be removed or the perspective divide flips and the triangle smears. */
internal int clip_near_plane(const v3 in[], int count, v3 out[]) {

	int o = 0;
	for (int i = 0; i < count; ++i) {
		v3 a = in[i];
		v3 b = in[(i+1) % count];
		bool a_in = a.z <= -near_plane;
		bool b_in = b.z <= -near_plane;

		if (a_in) {out[o++] = a;}

		if (a_in != b_in) {
			real32 t = (-near_plane - a.z) / (b.z - a.z);
			out[o++] = v3_make(a.x + (b.x - a.x) * t,
			                   a.y + (b.y - a.y) * t,
			                   -near_plane);
		}
	}
	return o;
}

typedef struct { real32 x, y, depth; } screen_vertex;

internal void raster_triangle(source_image *source,
                             screen_vertex v0, screen_vertex v1, screen_vertex v2,
                             uint8 r, uint8 g, uint8 b) {

	int w = source->width;
	int h = source->height;
	int stride = source->image->bytes_per_line;

	real32 min_x = v0.x < v1.x ? (v0.x < v2.x ? v0.x : v2.x) : (v1.x < v2.x ? v1.x : v2.x);
	real32 max_x = v0.x > v1.x ? (v0.x > v2.x ? v0.x : v2.x) : (v1.x > v2.x ? v1.x : v2.x);
	real32 min_y = v0.y < v1.y ? (v0.y < v2.y ? v0.y : v2.y) : (v1.y < v2.y ? v1.y : v2.y);
	real32 max_y = v0.y > v1.y ? (v0.y > v2.y ? v0.y : v2.y) : (v1.y > v2.y ? v1.y : v2.y);

	int x0 = (int)floorf(min_x), x1 = (int)ceilf(max_x);
	int y0 = (int)floorf(min_y), y1 = (int)ceilf(max_y);
	if (x0 < 0) {x0 = 0;}   if (y0 < 0) {y0 = 0;}
	if (x1 > w-1) {x1 = w-1;} if (y1 > h-1) {y1 = h-1;}

	/* edge function denominator, constant for the whole triangle */
	real32 area = (v1.x - v0.x)*(v2.y - v0.y) - (v2.x - v0.x)*(v1.y - v0.y);
	if (fabsf(area) < 0.0001f) {return;}
	real32 inv_area = 1.0f / area;

	for (int y = y0; y <= y1; ++y) {
		for (int x = x0; x <= x1; ++x) {

			real32 px = (real32)x + 0.5f;
			real32 py = (real32)y + 0.5f;

			/* barycentric weights via edge functions */
			real32 w0 = ((v1.x - px)*(v2.y - py) - (v2.x - px)*(v1.y - py)) * inv_area;
			real32 w1 = ((v2.x - px)*(v0.y - py) - (v0.x - px)*(v2.y - py)) * inv_area;
			real32 w2 = 1.0f - w0 - w1;

			/* small negative tolerance absorbs fp error on shared edges */
			if (w0 < -0.0001f || w1 < -0.0001f || w2 < -0.0001f) {continue;}

			/* perspective-correct interpolation would divide by 1/w */
			real32 depth = w0*v0.depth + w1*v1.depth + w2*v2.depth;
			if (depth < near_plane) {continue;}

			float *d = &source->depth[y*w + x];
			if (depth >= *d) {continue;}
			*d = depth;

			/* distance fog, so the finite ground plane fades into the sky
			   instead of ending on a hard visible edge */
			real32 fog = fog_amount(depth);

			real32 fr = (real32)r + (sky_horizon_r - (real32)r) * fog;
			real32 fg = (real32)g + (sky_horizon_g - (real32)g) * fog;
			real32 fb = (real32)b + (sky_horizon_b - (real32)b) * fog;

			int idx = y*stride + x*bytes_per_pixel;
			put_rgb(source->pixels + idx, source->byte_r, source->byte_g, source->byte_b,
			        (uint8)fr, (uint8)fg, (uint8)fb);
			source->pixels[idx + 3] = 0;
		}
	}
}

/* one lit, depth-tested triangle from world space to screen */
/* Scene triangle, shared by both renderers. Declared here rather than beside
   the scene builder because the software rasteriser below already needs it.
   is_marker marks the ring that stands in for the character, which is drawn
   emissive instead of being run through the lighting model. */
typedef struct {
	v3 a, b, c;
	uint8 is_marker;

	/* Set on triangles belonging to a placed object, carrying the instance
	   tint. The world is otherwise generated from a hash, so these are the
	   only triangles whose colour is not a pure function of their geometry. */
	uint8 object_tint_set;
	float tint_r, tint_g, tint_b;
} scene_triangle;

/* Face normal, worked out once here rather than duplicated in each of the two
   shading paths that need it. */
static void scene_triangle_normal(const scene_triangle *tri,
                                  real32 *out_x, real32 *out_y, real32 *out_z) {

	v3 n = v3_cross(v3_sub(tri->b, tri->a), v3_sub(tri->c, tri->a));
	*out_x = n.x; *out_y = n.y; *out_z = n.z;
}

/* Marker colour: warm amber against the cool blue grey of everything else,
   so the ring reads clearly at any distance. */
#define marker_col_r 255.0f
#define marker_col_g 170.0f
#define marker_col_b  40.0f

internal void draw_triangle(source_image *source, game_state *game,
                            const scene_triangle *tri) {

	const v3 w0 = tri->a, w1 = tri->b, w2 = tri->c;

	/* backface cull in world space using the signed area */
	v3 normal = v3_normalize(v3_cross(v3_sub(w1, w0), v3_sub(w2, w0)));
	v3 to_camera = v3_normalize(v3_sub(v3_make(game->player_x, game->player_y, game->player_z), w0));
	if (v3_dot(normal, to_camera) <= 0.0f) {return;}

	/* flat shading. The light is kept well off vertical so the ground
	   plane does not sit at full lambert and blow out to white. Marker
	   triangles are emissive and skip this entirely. */
	uint8 r, g, b;
	if (tri->is_marker) {
		r = (uint8)marker_col_r;
		g = (uint8)marker_col_g;
		b = (uint8)marker_col_b;
	} else {
		v3 light = v3_normalize(v3_make(-0.45f, 0.55f, -0.35f));
		real32 lambert = v3_dot(normal, light);
		if (lambert < 0.0f) {lambert = 0.0f;}

		r = (uint8)(30.0f + 185.0f * lambert);
		g = (uint8)(45.0f + 160.0f * lambert);
		b = (uint8)(85.0f + 120.0f * lambert);
	}

	v3 view[3] = {world_to_view(w0, game), world_to_view(w1, game), world_to_view(w2, game)};

	v3 clipped[8];
	int count = clip_near_plane(view, 3, clipped);
	if (count < 3) {return;}

	screen_vertex sv[8];
	real32 hw = (real32)source->width  * 0.5f;
	real32 hh = (real32)source->height * 0.5f;

	for (int i = 0; i < count; ++i) {
		real32 depth = -clipped[i].z;                 // camera looks down -Z
		real32 inv = focal_length / depth;
		sv[i].x = hw + clipped[i].x * inv;
		sv[i].y = hh - clipped[i].y * inv;            // screen Y grows downward
		sv[i].depth = depth;
	}

	/* a clipped near plane turns a triangle into a fan */
	for (int i = 1; i + 1 < count; ++i) {
		raster_triangle(source, sv[0], sv[i], sv[i+1], r, g, b);
	}
}

/* the cube geometry now lives in scene_push_cube, which both renderers share */


/* write the framebuffer to a binary PPM, so the engine can capture itself
   without depending on an external screenshot tool */
internal void write_screenshot(source_image *source, const char *path) {

	FILE *f = fopen(path, "wb");
	if (!f) {fprintf(stderr, "could not open %s\n", path); return;}

	fprintf(f, "P6\n%d %d\n255\n", source->width, source->height);

	for (int y = 0; y < source->height; ++y) {
		for (int x = 0; x < source->width; ++x) {
			int idx = y * source->image->bytes_per_line + x * bytes_per_pixel;
			/* the buffer is in the display's channel order, so read it back
			   through the same offsets to produce a true colour PPM */
			uint8 rgb[3] = {source->pixels[idx + source->byte_r],
			                source->pixels[idx + source->byte_g],
			                source->pixels[idx + source->byte_b]};
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
	fprintf(stderr, "wrote %s\n", path);
}

global_variable bool use_2d_pattern = false;
global_variable bool use_vulkan = true;	/* F2 flips between the GPU and software paths */

/* One shared description of the scene, consumed by both renderers.
   Keeping the geometry in a single place is what makes comparing the two
   paths a meaningful test: any difference in the output is a difference in
   the renderer, not in the scene it was handed. The type itself is declared
   earlier, next to draw_triangle, which needs it too. */

/* Triangle budget.
   529 chunks is (2*11+1)^2. Building every one of them would be about 124k
   triangles, so this cap is a backstop rather than the real limit: culling in
   build_scene discards chunks that are behind the camera, outside the view
   cone, or already fully fogged, which normally leaves well under 25k.

   The cap is NOT what decides how much world you get. Relying on it for that is
   what caused the earlier silent failure: at a ground step of 2 the ground
   alone needed 12800 triangles, the cap quietly stopped accepting more, and
   the result was missing ground with no error anywhere.

   90000 is a measured worst case with room to spare, not a guess. The peak
   comes from looking down: the view cone and the fog disc overlap completely,
   so culling cannot reject anything and every chunk inside the disc survives.

   Measured across pitch from straight down to straight up, over a 280 unit
   square, at 8 yaws, at the widest field of view the engine supports (4K):
   peak 36144, which is 40% of this cap. Even at 900x600 it is 19052.

   The headroom is deliberate. Sizing the cap to the exact peak means any
   camera angle the sweep missed clips the world, and the symptom is a hole in
   the ground with no error anywhere. A scene triangle is 40 bytes and a vertex
   24, so the full 90000 costs about 3.6MB of scene plus 6.5MB of vertex
   buffer. That is not a trade worth making, especially since the entire point
   of raising the cap is that the engine cannot see its own limits. */
#define scene_max_triangles 90000

#define scene_chunk_size      32.0f
#define scene_ground_step     4.0f
#define scene_chunks_radius   11     /* (2*11+1)^2 = 529 chunks, min reach 352 */
#define scene_cubes_per_side  4
#define scene_cube_spacing    8.0f

/* Tallest thing a chunk can contain. Cubes are at most 2 units and sit on the
   ground, so a chunk's world AABB is [ox,ox+32] x [0,2] x [oz,oz+32]. Used by
   the culler to bound a whole chunk with one test instead of 320. */
#define scene_chunk_height    2.0f

/* The GPU buffer has to hold the whole capped scene plus the sky triangle. If
   it is smaller the frame is quietly cut short at the end, which looks like
   missing geometry rather than a buffer problem, so it is a build failure. */
#if vk_vertex_capacity < ((scene_max_triangles + 1) * 3)
#error "vk_vertex_capacity cannot hold scene_max_triangles plus the sky vertices"
#endif

static scene_triangle scene[scene_max_triangles];
static uint32_t scene_triangle_count = 0;

/* Triangles culling asked for and the cap refused. Anything but zero here is
   a bug in the budget, so it gets printed rather than swallowed. */
static uint32_t scene_dropped = 0;

static void scene_reset(void) {scene_triangle_count = 0;}

static void scene_push(v3 a, v3 b, v3 c) {
	if (scene_triangle_count >= scene_max_triangles) {scene_dropped++; return;}
	scene_triangle_count++;
	scene[scene_triangle_count - 1].a = a;
	scene[scene_triangle_count - 1].b = b;
	scene[scene_triangle_count - 1].c = c;
	scene[scene_triangle_count - 1].is_marker = 0;
	/* Every new triangle starts untinted. Placed objects opt in explicitly,
	   so forgetting to clear this cannot leak one object's colour onto the
	   next thing pushed. */
	scene[scene_triangle_count - 1].object_tint_set = 0;
	scene[scene_triangle_count - 1].tint_r = 0.0f;
	scene[scene_triangle_count - 1].tint_g = 0.0f;
	scene[scene_triangle_count - 1].tint_b = 0.0f;
}

/* Push with an instance tint, so the object keeps its own colour through both
   renderers. */
static void scene_push_tinted(v3 a, v3 b, v3 c,
                              float tint_r, float tint_g, float tint_b) {
	scene_push(a, b, c);
	if (scene_triangle_count == 0) {return;}
	uint32 i = scene_triangle_count - 1;
	scene[i].object_tint_set = 1;
	scene[i].tint_r = tint_r;
	scene[i].tint_g = tint_g;
	scene[i].tint_b = tint_b;
}

/* Same as scene_push but tagged, so both renderers paint it in the marker
   colour instead of running it through the lighting model. */
static void scene_push_marker(v3 a, v3 b, v3 c) {
	if (scene_triangle_count >= scene_max_triangles) {scene_dropped++; return;}
	scene_triangle_count++;
	scene[scene_triangle_count - 1].a = a;
	scene[scene_triangle_count - 1].b = b;
	scene[scene_triangle_count - 1].c = c;
	scene[scene_triangle_count - 1].is_marker = 1;
}

/* Where the character is. In first person the character IS the camera, so
   it cannot be drawn: it sits exactly at the view origin. That makes it
   impossible to see that turning rotates around the character rather than
   around some fixed point in the world. This ring is the visible stand-in:
   it is pinned to the character's own X and Z, so when the camera turns,
   the ring turns with it and the world is seen to swing around it.

   Drawn as a ring plus four axis spokes, because the controls are axis
   based and the spokes show which way world +X and +Z actually point on
   screen. */
#define marker_inner_radius 0.85f
#define marker_outer_radius 1.15f
#define marker_spoke_outer  2.40f
#define marker_height      0.02f	/* just off the ground, no z fighting */

static void build_marker(const game_state *game) {

	const real32 cx = game->player_x;
	const real32 cz = game->player_z;
	const real32 y  = marker_height;

	/* Ring, one quad per segment. Wound the same way as the ground quads
	   so the outward face is up and backface culling keeps it visible. */
	const int segments = 32;
	for (int i = 0; i < segments; ++i) {
		real32 a0 = (real32)i       / (real32)segments * 6.2831853f;
		real32 a1 = (real32)(i + 1) / (real32)segments * 6.2831853f;

		v3 i0 = v3_make(cx + cosf(a0) * marker_inner_radius, y, cz + sinf(a0) * marker_inner_radius);
		v3 i1 = v3_make(cx + cosf(a1) * marker_inner_radius, y, cz + sinf(a1) * marker_inner_radius);
		v3 o0 = v3_make(cx + cosf(a0) * marker_outer_radius, y, cz + sinf(a0) * marker_outer_radius);
		v3 o1 = v3_make(cx + cosf(a1) * marker_outer_radius, y, cz + sinf(a1) * marker_outer_radius);

		scene_push_marker(i0, i1, o0);
		scene_push_marker(i1, o1, o0);
	}

	/* Four spokes along the world axes, pointing outward from the ring. */
	real32 axes[4][2] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
	for (int s = 0; s < 4; ++s) {
		real32 ax = axes[s][0], az = axes[s][1];
		real32 px = -az * 0.10f, pz = ax * 0.10f;	/* 45 degrees off the spoke */

		real32 bx = cx + ax * marker_outer_radius, bz = cz + az * marker_outer_radius;
		real32 tx = cx + ax * marker_spoke_outer,  tz = cz + az * marker_spoke_outer;

		v3 b1 = v3_make(bx - px, y, bz - pz);
		v3 b2 = v3_make(bx + px, y, bz + pz);
		v3 t1 = v3_make(tx - px, y, tz - pz);
		v3 t2 = v3_make(tx + px, y, tz + pz);

		scene_push_marker(b1, b2, t1);
		scene_push_marker(b2, t2, t1);
	}
}

/* Emit a cube as triangles, fixing each quad's winding from the geometry so
   the outward face is always the front face. Backface culling can then be
   left to whichever renderer is active. */
static void scene_push_cube(real32 cx, real32 cy, real32 cz, real32 size) {

	real32 h = size * 0.5f;
	v3 p[8];
	int i = 0;
	for (int sy = 0; sy < 2; ++sy) {
		for (int sz = 0; sz < 2; ++sz) {
			for (int sx = 0; sx < 2; ++sx) {
				p[i++] = v3_make(cx + (sx ? h : -h), cy + (sy ? h : -h), cz + (sz ? h : -h));
			}
		}
	}

	v3 centre = v3_make(cx, cy, cz);

	static const int quads[6][4] = {
		{0, 1, 3, 2},	/* -Y */
		{4, 6, 7, 5},	/* +Y */
		{0, 4, 5, 1},	/* -Z */
		{2, 3, 7, 6},	/* +Z */
		{0, 2, 6, 4},	/* -X */
		{1, 5, 7, 3},	/* +X */
	};

	for (int q = 0; q < 6; ++q) {
		int a = quads[q][0], b = quads[q][1], c = quads[q][2], d = quads[q][3];
		v3 normal = v3_cross(v3_sub(p[b], p[a]), v3_sub(p[c], p[a]));
		if (v3_dot(normal, v3_sub(p[a], centre)) < 0.0f) {
			int t; t = b; b = d; d = t;
		}
		scene_push(p[a], p[b], p[c]);
		scene_push(p[a], p[c], p[d]);
	}
}

/* The world streams in chunks keyed on ABSOLUTE world coordinates. The
   previous version re-generated the ground and cubes around the character
   every frame, so the whole world slid along with the camera: walking looked
   like it did nothing and turning appeared to pivot on the world origin
   rather than on the character, because every landmark was moving with you.
   Keying on chunk indices means a chunk always holds the same geometry
   wherever the character is, so the world stays put and is unbounded. */
static uint32_t scene_hash(int32_t cx, int32_t cz) {
	uint32_t h = (uint32_t)cx * 73856093u ^ (uint32_t)cz * 19349663u;
	h ^= h >> 13;
	h *= 0x5bd1e995u;
	h ^= h >> 15;
	return h;
}

static void build_chunk(int32_t cx, int32_t cz) {

	real32 ox = (real32)cx * scene_chunk_size;
	real32 oz = (real32)cz * scene_chunk_size;

	/* ground, wound so the normal points up */
	for (real32 gx = 0.0f; gx < scene_chunk_size; gx += scene_ground_step) {
		for (real32 gz = 0.0f; gz < scene_chunk_size; gz += scene_ground_step) {
			real32 x0 = ox + gx, x1 = ox + gx + scene_ground_step;
			real32 z0 = oz + gz, z1 = oz + gz + scene_ground_step;
			scene_push(v3_make(x0, 0, z0), v3_make(x0, 0, z1), v3_make(x1, 0, z0));
			scene_push(v3_make(x1, 0, z0), v3_make(x0, 0, z1), v3_make(x1, 0, z1));
		}
	}

	uint32_t seed = scene_hash(cx, cz);
	real32 cell = scene_chunk_size / (real32)scene_cubes_per_side;

	for (int i = 0; i < scene_cubes_per_side; ++i) {
		for (int j = 0; j < scene_cubes_per_side; ++j) {

			uint32_t roll = seed + (uint32_t)(i * 92837111u) + (uint32_t)(j * 689287499u);
			roll ^= roll >> 16;

			/* about half the cells carry a block, so the field has gaps */
			if ((roll % 100u) >= 55u) {continue;}

			real32 size = 1.0f + (real32)((roll >> 8) % 3u) * 0.5f;
			real32 bx = ox + (real32)i * cell + cell * 0.5f;
			real32 bz = oz + (real32)j * cell + cell * 0.5f;

			/* jitter inside the cell, also from the hash, so the blocks are
			   not on a perfect lattice */
			real32 jx = (real32)((roll >> 16) % 100u) / 100.0f - 0.5f;
			real32 jz = (real32)((roll >> 24) % 100u) / 100.0f - 0.5f;

			scene_push_cube(bx + jx * cell * 0.5f, size * 0.5f,
			                bz + jz * cell * 0.5f, size);
		}
	}
}

/* CHUNK CULLING
 *
 * At radius 11 the grid is 529 chunks and building all of them would be roughly
 * 124k triangles. Three tests throw most of that away before any geometry is
 * made, and all three are conservative: they only ever reject a chunk when no
 * part of it can reach the screen, so culling can never make something
 * disappear that would have been visible.
 *
 * The tests work on the chunk's bounding sphere rather than its box. A box
 * would need eight corner transforms; a sphere is one transform plus a
 * distance, and being conservative about the sphere only makes it reject
 * slightly less often, never more.
 *
 * THE CAMERA BASIS IS DERIVED FROM world_to_view, not re-derived from yaw and
 * pitch. An earlier version spelled the rotation out by hand and got the sign
 * conventions wrong, so the culler was testing against a cone pointing in a
 * different direction to the camera: the dot product between the two forward
 * vectors was 0.23. Chunks were being rejected against the wrong cone, which
 * punched holes in the terrain. Taking it from world_to_view means the culler
 * cannot disagree with the renderer even if the camera conventions change. */

/* Half diagonal of a chunk box, so the bounding sphere always contains it. */
static real32 scene_chunk_radius(void) {
	return 0.5f * sqrtf(scene_chunk_size*scene_chunk_size
	                  + scene_chunk_height*scene_chunk_height
	                  + scene_chunk_size*scene_chunk_size);
}

/* Camera basis in world space, extracted from world_to_view.

   world_to_view is orthonormal, so it is a pure rotation R with view = R*rel.
   Calling it on the three unit axes gives the three COLUMNS of R. Transposing
   gives the rows, and the world direction for a camera axis c is R^T*c, which
   for c = (0,0,-1) is the negated third row:

       right   = row 0 = (ex.x, ey.x, ez.x)
       up      = row 1 = (ex.y, ey.y, ez.y)
       forward = -row 2 = -(ex.z, ey.z, ez.z)

   Checked by feeding each back through world_to_view, which must return the
   camera axis it came from. scene_basis is declared in place_build.h so both
   files agree on the layout. */
static scene_basis scene_camera_basis(const game_state *game) {

	game_state probe = *game;
	probe.player_x = 0.0f; probe.player_y = 0.0f; probe.player_z = 0.0f;

	v3 ex = world_to_view(v3_make(1.0f, 0.0f, 0.0f), &probe);
	v3 ey = world_to_view(v3_make(0.0f, 1.0f, 0.0f), &probe);
	v3 ez = world_to_view(v3_make(0.0f, 0.0f, 1.0f), &probe);

	scene_basis b;
	b.right   = v3_make(ex.x, ey.x, ez.x);
	b.up      = v3_make(ex.y, ey.y, ez.y);
	b.forward = v3_make(-ex.z, -ey.z, -ez.z);

	return b;
}

/* Is any part of this chunk able to reach the screen?
   out_fog and out_frustum are incremented so the tests can tell which of the
   two tests did the rejecting. */
static int scene_chunk_visible(const game_state *game, int32_t cx, int32_t cz,
                               uint32_t *out_fog, uint32_t *out_frustum) {

	v3 centre = v3_make((real32)cx * scene_chunk_size + scene_chunk_size * 0.5f,
	                    scene_chunk_height * 0.5f,
	                    (real32)cz * scene_chunk_size + scene_chunk_size * 0.5f);

	/* distance from the camera, used for the fog test below */
	v3 to_centre = v3_sub(centre, v3_make(game->player_x, game->player_y,
	                                      game->player_z));
	real32 centre_dist = sqrtf(v3_dot(to_centre, to_centre));

	/* A chunk entirely beyond the fog is entirely horizon coloured, and the
	   sky behind it is the same colour, so drawing it cannot change a pixel.
	   This is the single biggest saving at radius 11: it cuts the grid down to
	   the disc the fog can actually reveal. */
	real32 r = scene_chunk_radius();
	if (centre_dist - r > fog_far) {if (out_fog) {(*out_fog)++;} return 0;}

	/* No frustum information available (tests, or a window that has not been
	   sized yet). Distance alone is then the whole test. */
	if (!game->cull_enabled || game->view_tan_v <= 0.0f) {return 1;}

	scene_basis basis = scene_camera_basis(game);

	/* camera space: forward is +Zc, so depth along the view axis */
	v3 rel = to_centre;
	real32 zc =  v3_dot(rel, basis.forward);
	real32 xc =  v3_dot(rel, basis.right);
	real32 yc =  v3_dot(rel, basis.up);

	/* behind the camera, and far enough back that its nearest part cannot
	   still be in front */
	if (zc + r < 0.0f) {if (out_frustum) {(*out_frustum)++;} return 0;}

	/* beyond the far plane */
	if (zc - r > far_plane) {if (out_frustum) {(*out_frustum)++;} return 0;}

	/* Outside the view cone.
	 *
	 * This has to be a proper sphere-versus-plane test, not an algebraic
	 * rearrangement of the cone inequality. The earlier version widened depth
	 * by the sphere radius and compared |x| against tan*depth, which is wrong:
	 * a sphere's corners spread laterally by more than that widening accounts
	 * for once the cone is wide, so chunks at the edge of the view were being
	 * rejected while genuinely visible.
	 *
	 * The cone is the intersection of four half-spaces through the camera
	 * origin. Inside means |x| <= tan*z, which is the pair x + tan*z >= 0 and
	 * -x + tan*z >= 0. Both keep a PLUS on the tan*z term, and that is the
	 * entire sign convention. Written as x - tan*z the expressions come out
	 * negative for points inside the cone, so every visible chunk is rejected:
	 * measured at 4 of 361 chunks surviving and 1064 triangles at a level
	 * camera, which is a black screen.
	 *
	 * A sphere is outside a plane when its centre's signed distance to that
	 * plane is less than -r. That is exact, so it rejects only when the whole
	 * sphere is behind the plane, never when any part is in front. */
	real32 tan_h = game->view_tan_h, tan_v = game->view_tan_v;

	/* signed distance from the chunk centre to each side plane, plus the
	   length of that plane's normal so the result is in real units */
	real32 plane_d[4] = { xc + tan_h*zc, -xc + tan_h*zc,
	                      yc + tan_v*zc, -yc + tan_v*zc };
	real32 plane_n[4] = { sqrtf(1.0f + tan_h*tan_h),
	                      sqrtf(1.0f + tan_h*tan_h),
	                      sqrtf(1.0f + tan_v*tan_v),
	                      sqrtf(1.0f + tan_v*tan_v) };

	for (int i = 0; i < 4; ++i) {
		if (plane_d[i] / plane_n[i] < -r) {
			if (out_frustum) {(*out_frustum)++;}
			return 0;
		}
	}

	return 1;
}

/* Chunks that survived culling, for the tests. Reset with the scene so a test
   can read it right after build_scene. */
uint32_t scene_chunks_total = 0;
uint32_t scene_chunks_built = 0;
uint32_t scene_chunks_culled_fog = 0;
uint32_t scene_chunks_culled_frustum = 0;

/* Placed objects go in after the terrain so they win the depth test
   against the ground they stand on. Defined with the bridge further down,
   declared here because build_scene comes first in the file. */
extern void build_placed_objects(const game_state *game);

static void build_scene(const game_state *game) {

	scene_reset();
	scene_chunks_total = 0;
	scene_chunks_built = 0;
	scene_chunks_culled_fog = 0;
	scene_chunks_culled_frustum = 0;

	int32_t pcx = (int32_t)floorf(game->player_x / scene_chunk_size);
	int32_t pcz = (int32_t)floorf(game->player_z / scene_chunk_size);

	for (int dz = -scene_chunks_radius; dz <= scene_chunks_radius; ++dz) {
		for (int dx = -scene_chunks_radius; dx <= scene_chunks_radius; ++dx) {
			scene_chunks_total++;
			if (!scene_chunk_visible(game, pcx + dx, pcz + dz,
			                         &scene_chunks_culled_fog,
			                         &scene_chunks_culled_frustum)) {continue;}
			scene_chunks_built++;
			build_chunk(pcx + dx, pcz + dz);
		}
	}

	build_placed_objects(game);

	/* The marker goes last so it lands on top of the ground it sits on. */
	build_marker(game);
}

/* ------------------------------------------------- placed object bridge --
 *
 * place_build.c emits geometry through these four calls rather than reaching
 * into the scene array directly, so it can be linked into the headless tests
 * without pulling in the renderers. They are thin: the scene array is a file
 * static, and keeping it that way means the object code cannot accidentally
 * depend on renderer state.
 */

static game_state place_view;
static const object_library *place_active_library;

/* Remember which library place_build_world should read. The editor sets this on
   entry, so the render path never reaches into the editor's globals. */
void place_bind_library(const object_library *lib) {place_active_library = lib;}

static void place_sync_view(const game_state *game) {place_view = *game;}

uint32_t place_scene_count(void) {return scene_triangle_count;}

void place_push_tinted(v3 a, v3 b, v3 c,
                       float tint_r, float tint_g, float tint_b) {
	scene_push_tinted(a, b, c, tint_r, tint_g, tint_b);
}

void place_push_cube(real32 cx, real32 cy, real32 cz, real32 size) {
	scene_push_cube(cx, cy, cz, size);
}

void place_set_tint(uint32_t triangle_index,
                    float tint_r, float tint_g, float tint_b) {
	if (triangle_index >= scene_triangle_count) {return;}
	scene[triangle_index].object_tint_set = 1;
	scene[triangle_index].tint_r = tint_r;
	scene[triangle_index].tint_g = tint_g;
	scene[triangle_index].tint_b = tint_b;
}

real32 place_player_x(void) {return place_view.player_x;}
real32 place_player_y(void) {return place_view.player_y;}
real32 place_player_z(void) {return place_view.player_z;}
real32 place_yaw(void) {return place_view.angle_yaw;}
real32 place_pitch(void) {return place_view.angle_pitch;}

scene_basis place_camera_basis(void) {
	return scene_camera_basis(&place_view);
}

/* Emit the player's placed objects into the scene. */
void build_placed_objects(const game_state *game) {
	if (!place_active_library) {return;}
	place_sync_view(game);
	place_build_world(&editor_world, place_active_library);
}

/* Flat lambert, evaluated once per face on the CPU so the GPU path only has
   to transform. This is the same lighting model the software renderer uses,
   which is what lets the two be compared pixel for pixel. */
static void scene_face_color(v3 w0, v3 w1, v3 w2, float *out_r, float *out_g, float *out_b) {

	v3 normal = v3_normalize(v3_cross(v3_sub(w1, w0), v3_sub(w2, w0)));
	v3 light = v3_normalize(v3_make(-0.45f, 0.55f, -0.35f));

	real32 lambert = v3_dot(normal, light);
	if (lambert < 0.0f) {lambert = 0.0f;}

	*out_r = (30.0f  + 185.0f * lambert) / 255.0f;
	*out_g = (45.0f  + 160.0f * lambert) / 255.0f;
	*out_b = (85.0f  + 120.0f * lambert) / 255.0f;
}

/* One place that decides a triangle's colour, so the software rasteriser and
   the Vulkan path cannot drift apart. */
static void scene_triangle_color(const scene_triangle *tri,
                                 float *out_r, float *out_g, float *out_b) {

	if (tri->is_marker) {
		*out_r = marker_col_r / 255.0f;
		*out_g = marker_col_g / 255.0f;
		*out_b = marker_col_b / 255.0f;
		return;
	}

	/* A placed object keeps its own swatch colour, shaded by the same lambert
	   model as everything else so it sits in the world rather than on top of
	   it. Tinting the base colour and running it through the identical lighting
	   means an object cannot tell itself apart from the terrain by shading
	   alone, only by hue, which is what makes it legible. */
	if (tri->object_tint_set) {
		real32 nx, ny, nz;
		scene_triangle_normal(tri, &nx, &ny, &nz);

		v3 normal = v3_normalize(v3_make(nx, ny, nz));
		v3 light  = v3_normalize(v3_make(-0.45f, 0.55f, -0.35f));
		real32 lambert = v3_dot(normal, light);
		if (lambert < 0.0f) {lambert = 0.0f;}

		*out_r = tri->tint_r * (30.0f + 185.0f * lambert) / 215.0f;
		*out_g = tri->tint_g * (30.0f + 185.0f * lambert) / 215.0f;
		*out_b = tri->tint_b * (30.0f + 185.0f * lambert) / 215.0f;
		if (*out_r > 1.0f) {*out_r = 1.0f;}
		if (*out_g > 1.0f) {*out_g = 1.0f;}
		if (*out_b > 1.0f) {*out_b = 1.0f;}
		return;
	}

	scene_face_color(tri->a, tri->b, tri->c, out_r, out_g, out_b);
}

internal void render_frame(source_image *source, display_image *display, game_state *game) {

	if (!source->image || !display->image) {return;}

	/* Sky, anchored to the projected horizon rather than to the top of the
	   window. The horizon sits at focal*tan(pitch) above centre, so when the
	   camera pitches the gradient follows it and the ground still meets the
	   sky with no seam. */
	real32 half_h = (real32)source->height * 0.5f;
	real32 horizon_y = half_h - focal_length * tanf(game->angle_pitch);

	for (int y = 0; y < source->height; ++y) {
		real32 t = 0.0f;
		if (horizon_y > 0.0f) {
			t = (horizon_y - (real32)y) / horizon_y;
		} else if (y < horizon_y) {
			t = 1.0f;
		}
		if (t < 0.0f) {t = 0.0f;}
		if (t > 1.0f) {t = 1.0f;}

		uint8 sr = (uint8)(sky_horizon_r + (sky_top_r - sky_horizon_r) * t);
		uint8 sg = (uint8)(sky_horizon_g + (sky_top_g - sky_horizon_g) * t);
		uint8 sb = (uint8)(sky_horizon_b + (sky_top_b - sky_horizon_b) * t);

		uint8 *row = source->pixels + y * source->image->bytes_per_line;
		for (int x = 0; x < source->width; ++x) {
			put_rgb(row + x*bytes_per_pixel, source->byte_r, source->byte_g, source->byte_b,
			        sr, sg, sb);
			row[x*bytes_per_pixel + 3] = 0;
		}
	}

	/* depth clear: far, not 0, so the first write always wins */
	for (int i = 0; i < source->width * source->height; ++i) {
		source->depth[i] = far_plane;
	}

	if (use_2d_pattern) {
		/* the old 2D pattern experiment, kept reachable */
		render_source(source, (int)(game->player_x * 8.0f), (int)(game->player_z * 8.0f));
	} else {
		build_scene(game);
		for (uint32_t i = 0; i < scene_triangle_count; ++i) {
			draw_triangle(source, game, &scene[i]);
		}
	}

	main_loop_render(source, display, 0, 0);
}

/* Flatten the shared scene into GPU vertices. Fog is applied per triangle
   from its distance to the camera, matching what the software renderer does
   per pixel closely enough to compare. */
/* Upper bound on panel geometry. A worst case panel is a background, a
   border, twelve library rows, two summary lines and two footer lines, most of
   it glyphs at six vertices each. This is generous; build_scene_vertices stops
   cleanly at whatever the vertex buffer allows regardless. */
#define panel_max_vertices 60000

/* Panel dimensions, refreshed from the window each frame the panel is built so
   a resize does not leave it drawn for the old size. */
static int32 panel_screen_width  = 900;
static int32 panel_screen_height = 600;

/* How see-through the placement preview is. Low enough to read the ground
   through it, high enough that its silhouette is obvious against the sky. */
#define ghost_alpha 0.45f

static uint32_t build_scene_vertices(const game_state *game, vk_vertex *out,
                                     uint32_t max_vertices,
                                     uint32_t *out_hud_first,
                                     uint32_t *out_hud_count,
                                     uint32_t *out_ghost_first,
                                     uint32_t *out_ghost_count) {

	build_scene(game);

	uint32_t written = 0;

	/* The sky is three vertices at the front of the buffer, already in clip
	   space, drawn as a separate call. The order matters: the projection
	   flips Y, so a triangle that is counter clockwise in clip space gets
	   backface culled. These three corners cover clip space, wound the same
	   way round as the scene. */
	if (max_vertices >= 3) {
		out[written++] = vk_vertex_make(-1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f);
		out[written++] = vk_vertex_make(-1.0f,  3.0f, 1.0f, 0.0f, 0.0f, 0.0f);
		out[written++] = vk_vertex_make( 3.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f);
	}
	for (uint32_t i = 0; i < scene_triangle_count; ++i) {
		if (written + 3 > max_vertices) {break;}

		const scene_triangle *tri = &scene[i];

		/* distance in camera space, which is what fog is keyed off */
		v3 centre = v3_make((tri->a.x + tri->b.x + tri->c.x) / 3.0f,
		                    (tri->a.y + tri->b.y + tri->c.y) / 3.0f,
		                    (tri->a.z + tri->b.z + tri->c.z) / 3.0f);
		v3 view = world_to_view(centre, (game_state *)game);
		real32 distance = -view.z;

		real32 fog = fog_amount(distance);

		float r, g, b;
		scene_triangle_color(tri, &r, &g, &b);
		r = r + (sky_horizon_r / 255.0f - r) * fog;
		g = g + (sky_horizon_g / 255.0f - g) * fog;
		b = b + (sky_horizon_b / 255.0f - b) * fog;

		out[written++] = vk_vertex_make(tri->a.x, tri->a.y, tri->a.z, r, g, b);
		out[written++] = vk_vertex_make(tri->b.x, tri->b.y, tri->b.z, r, g, b);
		out[written++] = vk_vertex_make(tri->c.x, tri->c.y, tri->c.z, r, g, b);
	}

	/* The placement ghost sits between the scene and the panel. It is world
	   geometry, so it is projected like the scene, but drawn as its own range
	   at a low alpha so the player can see the ground through it and tell it
	   apart from something already placed. */
	*out_ghost_first = written;
	*out_ghost_count = 0;

	if (editor_active && editor_library.count > 0) {
		place_sync_view(game);
		uint32_t before = scene_triangle_count;
		place_build_ghost(&editor_library, editor_selected_library);

		/* move the new triangles out of the scene array and into the vertex
		   buffer, keeping the scene array free of preview geometry so it
		   cannot be drawn twice or affect the fog and depth of the real scene */
		for (uint32_t i = before; i < scene_triangle_count; ++i) {
			const scene_triangle *tri = &scene[i];
			if (written + 3 > max_vertices) {break;}

			v3 centre = v3_make((tri->a.x + tri->b.x + tri->c.x) / 3.0f,
			                    (tri->a.y + tri->b.y + tri->c.y) / 3.0f,
			                    (tri->a.z + tri->b.z + tri->c.z) / 3.0f);
			v3 view = world_to_view(centre, (game_state *)game);
			real32 fog = fog_amount(-view.z);

			float r, g, b;
			scene_triangle_color(tri, &r, &g, &b);
			r = r + (sky_horizon_r / 255.0f - r) * fog;
			g = g + (sky_horizon_g / 255.0f - g) * fog;
			b = b + (sky_horizon_b / 255.0f - b) * fog;

			out[written++] = vk_vertex_make(tri->a.x, tri->a.y, tri->a.z, r, g, b);
			out[written++] = vk_vertex_make(tri->b.x, tri->b.y, tri->b.z, r, g, b);
			out[written++] = vk_vertex_make(tri->c.x, tri->c.y, tri->c.z, r, g, b);
		}
		*out_ghost_count = written - *out_ghost_first;

		/* drop the preview back out of the scene array */
		scene_triangle_count = before;
	}

	/* The panel is appended to the same buffer and handed to the renderer as a
	   separate draw range in HUD mode, which the vertex shader passes through
	   without projecting. It is drawn after the scene rather than merged into
	   it so the depth test cannot reject it against the ground. */
	*out_hud_first = written;
	*out_hud_count = 0;

	if (editor_panel_visible && editor_library.count > 0) {
		static panel_vertex panel_buf[panel_max_vertices];

		panel_state pstate;
		pstate.selected_library = editor_selected_library;
		pstate.selected_object  = editor_selected_object;
		pstate.object_count = 0;
		for (int32 i = 0; i < editor_world.count; ++i) {
			if (editor_world.items[i].used) {pstate.object_count++;}
		}

		uint32_t panel_n = panel_build(panel_buf, panel_max_vertices,
		                               (uint32_t)panel_screen_width,
		                               (uint32_t)panel_screen_height,
		                               &editor_library, &editor_world, &pstate);

		/* clip space to world space is the identity here: the HUD path in the
		   vertex shader uses the position as-is, so the panel's clip space
		   coordinates go in the position fields unchanged. */
		for (uint32_t i = 0; i < panel_n && written + 3 <= max_vertices; ++i) {
			out[written++] = vk_vertex_make(panel_buf[i].x, panel_buf[i].y, 0.0f,
			                               panel_buf[i].r, panel_buf[i].g,
			                               panel_buf[i].b);
		}
		*out_hud_count = written - *out_hud_first;
	}

	return written;
}

/* MOUSE LOOK :: drives the same two rotations as Q/E and R/V.
 *
 * The pointer is grabbed and kept pinned to the centre of the window, so
 * motion arrives as a stream of small relative deltas instead of running
 * into the screen edge. This is the only reliable way to turn continuously
 * without the cursor escaping.
 *
 * Everything here is in ROOT coordinates, not window coordinates. That is
 * deliberate. With a pointer grab active the x/y on MotionNotify are not
 * reliably window relative, and XWarpPointer with a NULL destination window
 * does not reliably mean window relative either. Mixing the two is how this
 * ended up applying a 200 pixel drag as 21 radians of yaw. x_root is always
 * root relative and XWarpPointer against an explicit root window is always
 * root relative, so using only those removes the ambiguity entirely.
 *
 * Radians per pixel of mouse travel. A 100 pixel nudge is about 14 degrees,
 * a drag across the 900 pixel window about 129 degrees.
 */
#define mouse_sensitivity 0.0025f

/* Hard cap on events handled in one frame, so a flood of input can never
   stop the frame from being drawn. */
#define max_events_per_frame 512

static long events_dropped  = 0;
static bool mouse_grabbed  = false;
static int  mouse_root_cx  = 0;	/* window centre, in root coordinates */
static int  mouse_root_cy  = 0;
static int  mouse_last_rx  = 0;	/* last seen pointer position, root coords */
static int  mouse_last_ry  = 0;

/* Set when a motion event arrived this frame. The position itself is only
   read once per frame, not once per event: see the drain loop below. */
static bool mouse_moved     = false;

/* A delta wider than the whole window is not a flick, it is the pointer
   being teleported: a window manager move, or coming back from another
   application. Acting on one of those spins the camera wildly, so the apply
   step drops anything that size. */

static void mouse_recentre(const display_image *d) {
	Display *dpy = d->display;
	Window child;
	int rx = 0, ry = 0;
	XTranslateCoordinates(dpy, d->window, DefaultRootWindow(dpy),
	                     0, 0, &rx, &ry, &child);
	mouse_root_cx = rx + d->width  / 2;
	mouse_root_cy = ry + d->height / 2;
	mouse_last_rx = mouse_root_cx;
	mouse_last_ry = mouse_root_cy;
}

/* Warp the pointer back to the centre. Using the root window explicitly is
   what makes these coordinates unambiguous. */
static void mouse_warp_to_centre(const display_image *d) {
	XWarpPointer(d->display, None, DefaultRootWindow(d->display),
	             0, 0, 0, 0, mouse_root_cx, mouse_root_cy);
}

/* A 1x1 cursor with every pixel zero. Cursors are depth 1, so a zero bit is
   transparent, which gives a cursor that draws nothing. The pointer is pinned
   to the centre of the window while the grab is held, so leaving it visible
   just parks a stray arrow in the middle of the screen. */
static Cursor mouse_blank_cursor = None;

static void mouse_hide_cursor(const display_image *d) {

	if (mouse_blank_cursor == None) {
		/* XFillRectangle takes its colour from the GC, not as an argument,
		   so the foreground has to be set to zero first. A zero bit in a
		   depth 1 cursor is transparent, which is what makes this invisible. */
		Pixmap pm = XCreatePixmap(d->display, d->window, 1, 1, (unsigned int)1);

		XGCValues gcv;
		gcv.foreground = 0;
		gcv.background = 0;
		GC gc = XCreateGC(d->display, pm, GCForeground | GCBackground, &gcv);
		XFillRectangle(d->display, pm, gc, 0, 0, 1, 1);
		XFreeGC(d->display, gc);

		/* fore and back are XColor pointers, not pixel values. Both are zero,
		   and for a monochrome cursor the server ignores the colour anyway. */
		XColor zero;
		zero.red = zero.green = zero.blue = 0;
		zero.pixel = 0;
		zero.flags = 0;
		zero.pad = 0;

		mouse_blank_cursor = XCreatePixmapCursor(d->display, pm, pm,
		                                        &zero, &zero, 0, 0);
		XFreePixmap(d->display, pm);
	}

	XDefineCursor(d->display, d->window, mouse_blank_cursor);
	XDefineCursor(d->display, d->window, mouse_blank_cursor);
}

static void mouse_show_cursor(const display_image *d) {
	XDefineCursor(d->display, d->window, None);
}

/* Grab the pointer and park it in the middle. owner_events is True so the
   engine keeps seeing motion even when the cursor would otherwise leave. */
static void mouse_grab(const display_image *d) {
	if (mouse_grabbed || !d->display) {return;}

	mouse_recentre(d);
	XGrabPointer(d->display, d->window, True,
	             ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
	             GrabModeAsync, GrabModeAsync,
	             None, None, CurrentTime);
	mouse_warp_to_centre(d);
	mouse_hide_cursor(d);
	XSync(d->display, False);

	mouse_grabbed = true;
}

static void mouse_release(const display_image *d) {
	if (!mouse_grabbed || !d->display) {return;}
	XUngrabPointer(d->display, CurrentTime);
	mouse_show_cursor(d);
	XSync(d->display, False);
	mouse_grabbed = false;
}

/* Called after a resize: the old centre is stale. Re-warp only if the
   pointer is still held, otherwise a released cursor would jump. */
static void mouse_regrab_if_held(const display_image *d) {
	if (!mouse_grabbed) {return;}
	mouse_recentre(d);
	mouse_warp_to_centre(d);
	XSync(d->display, False);
}

int main(int argc, char **argv) {

	/* The renderer is chosen at startup rather than toggled at runtime.
	   A window that has been presented through a Vulkan swapchain is owned by
	   the compositor, and XPutImage into that same window does not show up
	   reliably - the two paths genuinely cannot share one window. */
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--software") == 0) {use_vulkan = false;}
		if (strcmp(argv[i], "--vulkan")   == 0) {use_vulkan = true;}
		if (strcmp(argv[i], "--freeze")    == 0) {freeze_camera = true;}
	}
	if (!use_vulkan) {
		fprintf(stderr, "renderer: software (X11 XPutImage)\n");
	} else {
		fprintf(stderr, "renderer: vulkan\n");
	}

	source_image source_image = {};
	display_image display_image = {};
	alsa_stream sound = {};
	input_state input = {};
	game_state game = {};
	game.player_y = ground_eye_height;

	display_image.display = XOpenDisplay(NULL);

	if (!display_image.display) {
		fprintf(stderr, "\nCannot open display\n");
		return 1;
	}

	display_image.screen = DefaultScreen(display_image.display);
	display_image.visual = XDefaultVisual(display_image.display, display_image.screen);
	display_image.depth = XDefaultDepth(display_image.display, display_image.screen);

	int SCREEN_WIDTH = DisplayWidth(display_image.display, display_image.screen);
	int SCREEN_HEIGHT = DisplayHeight(display_image.display, display_image.screen);
	int initial_width = 900;
	int initial_height= 600;
	int MonitorRefreshHz = 100;
	int GameUpdateHz = MonitorRefreshHz;

	real32 TargetSecondsPerFrame = 1.0f / (real32)GameUpdateHz;
	real32 target_seconds_per_frame = TargetSecondsPerFrame;
	printf("Target seconds per frame: %f\n", TargetSecondsPerFrame);

	display_image.width = initial_width;
	display_image.height = initial_height;

	display_image.window = XCreateSimpleWindow(display_image.display, 
				   RootWindow(display_image.display, display_image.screen),
				   0, 0, initial_width, initial_height, 1,
				   BlackPixel(display_image.display, display_image.screen),
				   BlackPixel(display_image.display, display_image.screen));

	XSelectInput(display_image.display,
			display_image.window,
			StructureNotifyMask |
			ExposureMask |
			KeyPressMask |
			KeyReleaseMask |
			ButtonPressMask |
			PointerMotionMask);

	XMapWindow(display_image.display, display_image.window);
	display_image.gc = XCreateGC(display_image.display, display_image.window, 0, NULL); 	
	XFlush(display_image.display);

	/* take focus and come to the front, otherwise input goes elsewhere */
	XSetInputFocus(display_image.display, display_image.window, RevertToParent, CurrentTime);
	XRaiseWindow(display_image.display, display_image.window);

	XStoreName(display_image.display, display_image.window, welcome_string);

	XSizeHints* sizeHints = XAllocSizeHints();
	sizeHints->flags = PMinSize;
	sizeHints->min_width = 500;
	sizeHints->min_height = 300;
	XSetNormalHints(display_image.display, display_image.window, sizeHints);
	XFree(sizeHints);

	if (!create_source_image(&source_image, &display_image,
				initial_width, initial_height,
				SCREEN_WIDTH, SCREEN_HEIGHT)) {
		fprintf(stderr, "\nFailed to create initial image\n");
		return 1;
	}

	bool sound_ok = false;
	if (init_sound(&sound) == 0) {
		if (sound_start_thread(&sound) == 0) {
			startup_sound(&sound);
			sound_ok = true;
		} else {
			fprintf(stderr, "audio: feeder thread failed to start\n");
		}
	} 

	/* the destination XImage has to exist before anything can be rendered,
	   otherwise render_frame bails on a NULL image and the window stays
	   black until some event happens to resize it */
	scale_destination_image(&display_image, display_image.width, display_image.height);
	if (!display_image.image) {
		fprintf(stderr, "\nFailed to create destination image\n");
		return 1;
	}

	vk_context vk = {};
	/* Size comes from vulkan_renderer.h, where it sits next to the allocation
	   that has to match it. Checked against the triangle cap there. */
	static vk_vertex scene_vertices[vk_vertex_capacity];
	if (use_vulkan) {
		/* the window has to be mapped and sized before a surface is made */
		XSync(display_image.display, False);
		if (!vk_init(&vk, display_image.display, display_image.window,
		             (uint32_t)display_image.width, (uint32_t)display_image.height)) {
			fprintf(stderr, "vulkan init failed, falling back to software rendering\n");
			use_vulkan = false;
		}
	}

	if (!use_vulkan) {
		render_frame(&source_image, &display_image, &game);
	} else {
		vk_frame boot_frame = {0};
		boot_frame.cam_y = game.player_y;
		boot_frame.clear_r = sky_top_r / 255.0f;
		boot_frame.clear_g = sky_top_g / 255.0f;
		boot_frame.clear_b = sky_top_b / 255.0f;
		vk_render(&vk, &boot_frame, NULL, 0, 0, 0, 0, 0, ghost_alpha);
	}

	uint64 last_counter;
	performance_counter(&last_counter);
	uint64 last_frame_counter = last_counter;
	int64 last_cycle_count = __rdtsc();

	real32 accumulator = 0.0f;
	uint64 frame_count = 0;
	uint64 total_updates = 0;
	uint64 last_report = last_counter;

	/* STEP 1:: without this the loop spins as fast as the CPU allows,
	   burns a core, and floods stdout. Present at a fixed rate instead. */
	uint64 next_present;
	performance_counter(&next_present);

	/* Take the pointer once the window has its real size. Grabbing before
	   the first resize would park it at a centre that is about to move. */
	mouse_recentre(&display_image);
	mouse_grab(&display_image);
	fprintf(stderr, "mouse look on: move to turn and look, M releases, Esc quits\n");

	while (is_running) {

		/* 1:: drain events into input state

		   Bounded on purpose. A pointer grab plus a fast mouse can outrun the
		   drain, and an unbounded while(XPending(...)) would then never reach
		   the render step at all: the game would sit at a fixed camera and
		   look frozen. Whatever is left over is picked up next frame, so
		   nothing is lost, and the leftover count is reported when it happens. */
		int events_handled = 0;
		while (XPending(display_image.display)) {
			if (events_handled >= max_events_per_frame) {
				events_dropped += XPending(display_image.display);
				break;
			}
			events_handled++;
			XEvent event;
			XNextEvent(display_image.display, &event);

			switch (event.type) {

				case (ConfigureNotify): {
					int current_width = event.xconfigure.width;
					int current_height = event.xconfigure.height;
				    
					if (current_width != display_image.width || current_height != display_image.height) {
						scale_destination_image(&display_image, current_width, current_height);
						XSync(display_image.display, False);
					}
					    

					/* the grab centre follows a resize, otherwise the first
					   motion event after one reports a huge bogus delta */
					mouse_recentre(&display_image);
					mouse_regrab_if_held(&display_image);
				} break;

				case (MotionNotify): {
					/* Record where the pointer is and do nothing else here.
					   Applying the rotation per event looks right and is wrong:
					   the X server coalesces pointer motion, so a frame can
					   deliver one event for a pointer that moved several times,
					   and any per event reference point throws away everything
					   in between. Measured: a 240 pixel drag registered as 60.

					   Reading the net offset from the window centre once per
					   frame is correct whether the server delivers one event or
					   twenty, and it costs exactly one warp per frame. */
					if (!mouse_grabbed) {break;}

					/* Ignore an event that lands exactly on the centre. That is
					   our own re-centre coming back, not the player moving.
					   Taking it would overwrite the real movement recorded
					   earlier in the same frame, because only the last event
					   in the frame is read. Left in, the read is almost always
					   zero: a 240 pixel drag registered as 30. */
					if (event.xmotion.x_root == mouse_root_cx &&
					    event.xmotion.y_root == mouse_root_cy) {break;}

					mouse_last_rx = event.xmotion.x_root;
					mouse_last_ry = event.xmotion.y_root;
					mouse_moved   = true;
				} break;

				case (Expose): {
				} break;

				case (KeyPress): {
					KeySym keysym = event_keysym(&event.xkey);

					if (keysym == XK_F12) {
						write_screenshot(&source_image, "screenshot.ppm");
					}

					if (keysym == XK_p) {
						use_2d_pattern = !use_2d_pattern;
					}

					/* M releases or re-takes the pointer. Escape still quits, so
					   without this there would be no way to get the cursor back
					   without leaving the game. */
					if (keysym == XK_m) {
						if (mouse_grabbed) {
							mouse_release(&display_image);
							fprintf(stderr, "mouse look off (M to resume)\n");
						} else {
							mouse_grab(&display_image);
							fprintf(stderr, "mouse look on\n");
						}
					}

					if (keysym == XK_f) {
						player_mode = (player_mode == move_grounded) ? move_fly : move_grounded;
						if (player_mode == move_fly) {
							fprintf(stderr, "mode: fly (space up, c down)\n");
						} else {
							fprintf(stderr, "mode: grounded (wasd on the surface)\n");
							game.player_y = ground_eye_height;
						}
					}

					/* F2 is deliberately a no-op hint: switching renderers at
					   runtime does not work, see the note in main(). Restart
					   with --software or --vulkan instead. */
					if (keysym == XK_F2) {
						fprintf(stderr, "renderer is fixed at startup, use --software/--vulkan\n");
					}

					if (keysym == XK_F11) {
						if (!is_fullscreen) {
							XMoveResizeWindow(display_image.display,
									  display_image.window, 0, 0,
									  SCREEN_WIDTH, SCREEN_HEIGHT);
							scale_destination_image(&display_image, SCREEN_WIDTH, SCREEN_HEIGHT);
							is_fullscreen = true;
							XSync(display_image.display, False);
						}
					}

					input_handle_event(&input, keysym, true);
				} break;

				case (KeyRelease): {
					KeySym keysym = event_keysym(&event.xkey);
					input_handle_event(&input, keysym, false);
				} break;

				case (DestroyNotify): {
					is_running = false;
				} break;

				case (ButtonPress): {
				} break;

				default: {
				} break;
			}	 
		}

		/* 1b:: apply the mouse look for this frame, once.

		   The pointer is held near the window centre, so its offset from that
		   centre IS the movement since the last time we re-centred. One warp
		   per frame re-centres it again, which caps the cost at a single round
		   trip to the X server per frame no matter how fast the mouse moves.

		   Re-centring raises another motion event, which arrives next frame
		   with an offset of zero, so it cannot feed back into more warps. */
		if (mouse_grabbed && mouse_moved) {
			mouse_moved = false;

			int dx = mouse_last_rx - mouse_root_cx;
			int dy = mouse_last_ry - mouse_root_cy;

			/* A grab, a window manager move, or coming back from another
			   application all teleport the pointer. The grab should keep it
			   inside the window, so anything near the window size means
			   something else moved it: drop that rather than snap the camera
			   round. */
			int limit = (display_image.width  > display_image.height
			             ? display_image.width : display_image.height) + 1;
			if (dx <= limit && dx >= -limit && dy <= limit && dy >= -limit) {
				/* Both signs measured against the engine conventions: yaw
				   positive turns left, so dragging right turns right and
				   subtracts; pitch positive looks down, and the y axis grows
				   downward, so dragging down adds. */
				input.look_yaw   -= (real32)dx * mouse_sensitivity;
				input.look_pitch += (real32)dy * mouse_sensitivity;
			}

			mouse_warp_to_centre(&display_image);
		}

		/* 2:: STEP 1:: fixed timestep, simulation is decoupled from refresh.
		   NOTE:: this must measure the whole frame *including* the pacing
		   sleep below, so it keeps its own counter and is not the same
		   variable the work profiler uses. */
		uint64 frame_counter;
		performance_counter(&frame_counter);
		real32 frame_seconds = (real32)(frame_counter - last_frame_counter) / (real32)COUNTER_FREQUENCY;
		last_frame_counter = frame_counter;

		if (frame_seconds > max_accumulated_seconds) {
			frame_seconds = max_accumulated_seconds;
		}
		accumulator += frame_seconds;

		int update_count = 0;
		while (accumulator >= target_update_seconds) {
			update_game(&game, &input, sound_ok ? &sound : NULL, target_update_seconds);
			accumulator -= target_update_seconds;
			update_count++;

			if (update_count >= max_updates_per_frame) {
				accumulator = 0.0f;
				break;
			}
		}

		/* only forget edges once the simulation has actually consumed them,
		   otherwise a frame faster than the update rate drops input */
		if (update_count > 0) {
			input_clear_edges(&input);
		}

		/* Culling needs the real projection, so the half angle tangents are
		   refreshed from the current window size every frame. A resize changes
		   the aspect ratio and therefore the horizontal field of view, and
		   culling against a stale cone would clip geometry at the screen edge. */
		game.cull_enabled = 1;
		game.view_tan_v = ((real32)display_image.height * 0.5f) / focal_length;
		game.view_tan_h = game.view_tan_v
		                * ((real32)display_image.width / (real32)display_image.height);

		/* A dropped triangle means the cap refused geometry that was asked for,
		   which is the silent failure this engine had once. Report it loudly
		   rather than rendering a hole and saying nothing. */
		if (scene_dropped > 0) {
			fprintf(stderr, "scene: dropped %u triangles, cap is %d (raise it)\n",
			        scene_dropped, scene_max_triangles);
			scene_dropped = 0;
		}

		/* 3:: present, once per displayed frame */
		if (use_vulkan) {

			/* the window manager may have resized the window behind our back,
			   in which case the swapchain images are the wrong size */
			if (vk_needs_rebuild(&vk, (uint32_t)display_image.width,
			                     (uint32_t)display_image.height)) {
				if (!vk_rebuild(&vk, (uint32_t)display_image.width,
				                (uint32_t)display_image.height)) {
					fprintf(stderr, "vulkan: swapchain rebuild failed\n");
					use_vulkan = false;
				}
			}

			if (use_vulkan) {
				panel_screen_width  = display_image.width;
				panel_screen_height = display_image.height;

				uint32_t hud_first = 0, hud_count = 0;
				uint32_t ghost_first = 0, ghost_count = 0;
				uint32_t vertex_count = build_scene_vertices(&game, scene_vertices,
				                                              vk_vertex_capacity,
				                                              &hud_first, &hud_count,
				                                              &ghost_first, &ghost_count);
				vk_frame frame;
				frame.cam_x = game.player_x;
				frame.cam_y = game.player_y;
				frame.cam_z = game.player_z;
				frame.yaw = game.angle_yaw;
				frame.pitch = game.angle_pitch;
				/* match the software renderer's projection exactly: it uses a
				   focal length in pixels, so the vertical field of view is
				   2*atan(half_height / focal) */
				frame.fov_y = 2.0f * atanf(((float)display_image.height * 0.5f) / focal_length);
				frame.clear_r = sky_top_r / 255.0f;
				frame.clear_g = sky_top_g / 255.0f;
				frame.clear_b = sky_top_b / 255.0f;
				frame.horizon_r = sky_horizon_r / 255.0f;
				frame.horizon_g = sky_horizon_g / 255.0f;
				frame.horizon_b = sky_horizon_b / 255.0f;
				frame.top_r = sky_top_r / 255.0f;
				frame.top_g = sky_top_g / 255.0f;
				frame.top_b = sky_top_b / 255.0f;
				/* same anchoring the software renderer uses: the projected
				   horizon, so the gradient tracks the camera pitch */
				frame.horizon_y = (float)display_image.height * 0.5f
				                - focal_length * tanf(game.angle_pitch);

				vk_render(&vk, &frame, scene_vertices, vertex_count, hud_first, hud_count,
			           ghost_first, ghost_count, ghost_alpha);
			}
		} else {
			render_frame(&source_image, &display_image, &game);
			XFlush(display_image.display);
		}

		/* pace ourselves to the target frame rate */
		uint64 now;
		performance_counter(&now);
		next_present += (uint64)((real64)COUNTER_FREQUENCY * target_seconds_per_frame);
		if (now < next_present) {
			uint64 remaining = next_present - now;
			struct timespec ts;
			ts.tv_sec = (time_t)(remaining / COUNTER_FREQUENCY);
			ts.tv_nsec = (long)(remaining % COUNTER_FREQUENCY);
			nanosleep(&ts, NULL);
		} else {
			/* we're behind schedule, don't accumulate debt */
			next_present = now;
		}

		#if defined(DEBUG)

			uint64 end_counter;
			performance_counter(&end_counter);
			int64 end_cycle_count = __rdtsc();

			/* both of these span the whole frame, pacing sleep included */
			int64 cycles_elapsed = end_cycle_count - last_cycle_count;
			int64 counter_elapsed = end_counter - last_counter;
			if (counter_elapsed <= 0) {counter_elapsed = 1;}

			frame_count++;
			total_updates += (uint64)update_count;

			/* report once a second, averaged, rather than per frame: a single
			   frame is far too noisy to read a rate off */
			if (end_counter - last_report >= COUNTER_FREQUENCY) {
				int64 span = end_counter - last_report;
				real64 fps       = (real64)frame_count * (real64)COUNTER_FREQUENCY / (real64)span;
				real64 ups       = (real64)total_updates * (real64)COUNTER_FREQUENCY / (real64)span;
				real64 mc_per_s  = (real64)cycles_elapsed * (real64)COUNTER_FREQUENCY /
				                   (real64)span / 1000000.0;

			printf("%.1f fps | %.1f updates/s | %.0f Mcycles/s | last frame %d updates",
				       fps, ups, mc_per_s, update_count);
			if (events_dropped) {
				printf(" | %ld EVENTS DROPPED", events_dropped);
				events_dropped = 0;
			}
			printf("\n");

				last_report = end_counter;
				frame_count = 0;
				total_updates = 0;
			}

			last_counter = end_counter;
			last_cycle_count = end_cycle_count;

		#endif

	}	 

	/* hand the cursor back before tearing the window down, or it stays
	   pinned to the centre until the pointer leaves the screen */
	mouse_release(&display_image);

	/* stop the feeder before the PCM is closed underneath it, and let the
	   tail of the last buffer play rather than cutting it off */
	shutdown_sound(&sound);

	if (vk.initialised) {
		vk_shutdown(&vk);
	}

	if (mouse_blank_cursor != None) {
		XFreeCursor(display_image.display, mouse_blank_cursor);
	}

	XDestroyImage(source_image.image);
		XDestroyImage(display_image.image);
		XFreeGC(display_image.display, display_image.gc);
		XDestroyWindow(display_image.display, display_image.window);
		XCloseDisplay(display_image.display);
		return 0;  
}
