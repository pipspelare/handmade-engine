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

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;

typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;

typedef float real32;
typedef double real64;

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
	key_space, key_c, key_f, key_q, key_e,
	key_look_up, key_look_down, key_mouse_toggle,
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
	XK_space, XK_c, XK_f, XK_q, XK_e,
	XK_r, XK_v, XK_m,
	XK_1, XK_2, XK_3, XK_4, XK_5, XK_6, XK_7, XK_8,
};

/* The arrows only ever turn the camera. WASD only ever moves the character.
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

/* STEP 2:: helpers - events set state, update polls it */
internal int input_key_from_keysym(KeySym keysym) {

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

	/* MOVEMENT IS THE ARROWS ONLY, and they follow the view.
	   Turning with Q or E has to change which way you walk: press up after
	   turning and you go the way you are now looking. These used to be fixed
	   world axes instead, so up always walked world -Z no matter where you
	   looked, which meant up walked sideways or backwards after a turn.

	   The basis comes from the same yaw convention world_to_view uses, so the
	   arrows and the camera can never disagree about which way is forward:

	     forward = (-sin(yaw), -cos(yaw))   at yaw 0 that is world -Z
	     right   = ( cos(yaw), -sin(yaw))   at yaw 0 that is world +X

	   These were derived by solving world_to_view for the world direction
	   that lands on view -Z, and checked against the camera facing table. */
	real32 forward_amount = 0.0f;
	real32 strafe_amount  = 0.0f;

	if (input_is_down(input, key_up))    {forward_amount += 1.0f;}
	if (input_is_down(input, key_down))  {forward_amount -= 1.0f;}
	if (input_is_down(input, key_right)) {strafe_amount  += 1.0f;}
	if (input_is_down(input, key_left))  {strafe_amount  -= 1.0f;}

	if (forward_amount != 0.0f || strafe_amount != 0.0f) {
		/* normalised, so a diagonal is not faster than a single axis */
		real32 len = sqrtf(forward_amount*forward_amount + strafe_amount*strafe_amount);
		real32 f = forward_amount / len;
		real32 s = strafe_amount  / len;

		real32 sy = sinf(game->angle_yaw);
		real32 cy = cosf(game->angle_yaw);

		game->player_x += (-sy * f + cy * s) * move_speed * dt;
		game->player_z += (-cy * f - sy * s) * move_speed * dt;
	}

	/* Only the fly mode can leave the surface. In grounded mode the height
	   is pinned, so the arrows can only slide along the ground. Height is
	   space and c, not the up and down arrows: those steer, the same as in
	   grounded mode, so turning works identically in both. */
	if (player_mode == move_fly) {
		if (input_is_down(input, key_space)) {game->player_y += move_speed * dt;}
		if (input_is_down(input, key_c))     {game->player_y -= move_speed * dt;}
	} else {
		game->player_y = ground_eye_height;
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

	game->update_count++;
}

/* STEP 4:: 3D
   Plain C types on purpose. The vec3 in vector-engine-implementation.h is
   C++ and the brief is to avoid C++ features, so the engine has its own. */

typedef struct { real32 x, y, z; } v3;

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
   exactly scene_chunk_size * scene_chunks_radius = 64 units and the reach
   varies between 64 and 96. Fully fogging at 46 leaves margin inside that
   floor, so the world boundary can never show up in any direction. */
#define fog_near 12.0f
#define fog_far  46.0f

internal v3 v3_make(real32 x, real32 y, real32 z) {
	v3 r; r.x = x; r.y = y; r.z = z; return r;
}

internal v3 v3_sub(v3 a, v3 b) {return v3_make(a.x - b.x, a.y - b.y, a.z - b.z);}

internal v3 v3_cross(v3 a, v3 b) {
	return v3_make(a.y*b.z - a.z*b.y,
	               a.z*b.x - a.x*b.z,
	               a.x*b.y - a.y*b.x);
}

internal real32 v3_dot(v3 a, v3 b) {return a.x*b.x + a.y*b.y + a.z*b.z;}

internal v3 v3_normalize(v3 a) {
	real32 len = sqrtf(v3_dot(a, a));
	if (len < 0.000001f) {return v3_make(0, 0, 0);}
	return v3_make(a.x/len, a.y/len, a.z/len);
}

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
			real32 fog = (depth - fog_near) / (fog_far - fog_near);
			if (fog < 0.0f) {fog = 0.0f;}
			if (fog > 1.0f) {fog = 1.0f;}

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
} scene_triangle;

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

/* Triangle budget. 25 chunks x (128 ground + up to 192 cube) = 8000, inside
   the cap. Ground quads are 4 units, not 2: at 2 units the ground alone
   needed 12800 triangles and silently overflowed, dropping the ground with
   no error at all. */
#define scene_max_triangles 12000

#define scene_chunk_size      32.0f
#define scene_ground_step     4.0f
#define scene_chunks_radius   2      /* (2*2+1)^2 = 25 chunks around the character */
#define scene_cubes_per_side  4
#define scene_cube_spacing    8.0f

static scene_triangle scene[scene_max_triangles];
static uint32_t scene_triangle_count = 0;

static void scene_reset(void) {scene_triangle_count = 0;}

static void scene_push(v3 a, v3 b, v3 c) {
	if (scene_triangle_count >= scene_max_triangles) {return;}
	scene_triangle_count++;
	scene[scene_triangle_count - 1].a = a;
	scene[scene_triangle_count - 1].b = b;
	scene[scene_triangle_count - 1].c = c;
	scene[scene_triangle_count - 1].is_marker = 0;
}

/* Same as scene_push but tagged, so both renderers paint it in the marker
   colour instead of running it through the lighting model. */
static void scene_push_marker(v3 a, v3 b, v3 c) {
	if (scene_triangle_count >= scene_max_triangles) {return;}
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

static void build_scene(const game_state *game) {

	scene_reset();

	int32_t pcx = (int32_t)floorf(game->player_x / scene_chunk_size);
	int32_t pcz = (int32_t)floorf(game->player_z / scene_chunk_size);

	for (int dz = -scene_chunks_radius; dz <= scene_chunks_radius; ++dz) {
		for (int dx = -scene_chunks_radius; dx <= scene_chunks_radius; ++dx) {
			build_chunk(pcx + dx, pcz + dz);
		}
	}

	/* The marker goes last so it lands on top of the ground it sits on. */
	build_marker(game);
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
static uint32_t build_scene_vertices(const game_state *game, vk_vertex *out,
                                     uint32_t max_vertices) {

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

		real32 fog = (distance - fog_near) / (fog_far - fog_near);
		if (fog < 0.0f) {fog = 0.0f;}
		if (fog > 1.0f) {fog = 1.0f;}

		float r, g, b;
		scene_triangle_color(tri, &r, &g, &b);
		r = r + (sky_horizon_r / 255.0f - r) * fog;
		g = g + (sky_horizon_g / 255.0f - g) * fog;
		b = b + (sky_horizon_b / 255.0f - b) * fog;

		out[written++] = vk_vertex_make(tri->a.x, tri->a.y, tri->a.z, r, g, b);
		out[written++] = vk_vertex_make(tri->b.x, tri->b.y, tri->b.z, r, g, b);
		out[written++] = vk_vertex_make(tri->c.x, tri->c.y, tri->c.z, r, g, b);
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
	#define vk_vertex_capacity 65536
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
		vk_render(&vk, &boot_frame, NULL, 0, 0, 0);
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
					KeySym keysym;
					char keybuf[8];
					XLookupString(&event.xkey, keybuf, sizeof(keybuf), &keysym, NULL);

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
					KeySym keysym;
					char keybuf[8];
					XLookupString(&event.xkey, keybuf, sizeof(keybuf), &keysym, NULL);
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
				uint32_t vertex_count = build_scene_vertices(&game, scene_vertices,
				                                              vk_vertex_capacity);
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

				vk_render(&vk, &frame, scene_vertices, vertex_count, 0, 0);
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
