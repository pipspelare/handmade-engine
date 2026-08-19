#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xos.h>
#include <math.h>
#include <alsa/asoundlib.h>
#include <x86intrin.h> // __rdtsc() for cycles


#define internal static
#define global_variable static
#define local_persist static
#define bytes_per_pixel 4
#define PI 3.14159265358979323846

// counters
#define DEBUG
#if defined(DEBUG)
#include "performance_counter.h"
#endif

global_variable bool is_running = True;
global_variable bool is_fullscreen = False;
global_variable const char *welcome_string = "WINDOW NAME";

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;

typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;

typedef struct {
	Display *display;
	Window window;
	GC gc;
	Visual *visual;
	XImage *image;
	uint8 *pixels;
	uint8 screen = DefaultScreen(&display);
	int width, height;
	int depth;

} display_image;

typedef struct {
	XImage *image;
	uint8* pixels;
	int width, height;

} source_image;

typedef struct {
	snd_pcm_t *pcm;
	snd_pcm_hw_params_t *parameters;
	snd_pcm_format_t format;
	snd_pcm_access_t access;
	uint32 rate = 48000;
	int channels;
	float last_phase;

} alsa_stream;

internal bool create_source_image(source_image *source,
				display_image *display,
				int initial_width,
				int initial_height) { // TODO:: add error handling in case image
							   // cannot be created in initial call

	if (display->height) {free(display->pixels);}

	int pitch = initial_width * bytes_per_pixel;
	int allocation_size = initial_height * initial_width * bytes_per_pixel; 

	source->pixels = (uint8*)malloc(allocation_size);
	source->width = initial_width;
	source->height = initial_height;
	
	source->image = XCreateImage(display->display, display->visual, display->depth, 
	    		     ZPixmap, 0, (char*)source->pixels, 
	   		     initial_width, initial_height, 32, pitch);
	if (source->image) {
		return true;
	}
	return false;
}

internal void render_source(source_image *source, int XOffSet, int YOffSet) {

	if (!source->image) {return;}

	for (int y = 0; y < source->height; ++y) {
		for (int x = 0; x < source->width; ++x) {
			int idx = y * source->image->bytes_per_line + x * bytes_per_pixel;

			uint8 blue = sqrt(sin(x)*source->height) - sqrt(sin(y)*source->height) + XOffSet;
			if (blue > 100) blue = 0;

			// uint8 green = (cos(x)*source->height) + (cos(y)*source->height) - sqrt(x*y) - XOffSet;
			// if (green > 50) green = 0;
			//
			// uint8 red = (sqrt(y-x*sin(x)*XOffSet) + sin(cos(XOffSet*y)) + XOffSet*10) + sqrt(x*x - y*y);
			// if (red < 250) red = x*x;
			// if (red > 200) red = sqrt(sin(x)*source->height) - sqrt(sin(y)*source->height) + XOffSet*10;


			source->pixels[idx] = x + XOffSet; // blue; // ((x*x^y*y^x) - x*x*y*y) - XOffSet*3;
			source->pixels[idx + 1] = 0;
			source->pixels[idx + 2] = 0;
			source->pixels[idx + 3] = 0;	

		}
	}
}

internal void main_loop_render(source_image *source, display_image *display, int XOffset, int YOffSet) {

	if (!source->image || !display->image) return;
	render_source(source, XOffset, YOffSet);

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

internal void resize_destination_image(source_image *source, display_image *display, int new_width, int new_height) {

	int new_pitch = new_width * bytes_per_pixel;

	// allocate slightly more then needed - to much syscalls on resize ->
	uint8 *new_pixels = (uint8*)malloc((size_t)new_pitch * new_height);
	if (!new_pixels) return;

	for (int y = 0; y < new_height; ++y) {
		int src_y = (y * source->height) / new_height;
		uint8 *dst_row = new_pixels + y * new_pitch;
		uint8 *src_row = source->pixels + src_y * source->image->bytes_per_line;

		for (int x = 0; x < new_width; ++x) {
		int src_x = (x * source->width) / new_width;
		uint8 *src = src_row + src_x * bytes_per_pixel;
		uint8 *dst = dst_row + x * bytes_per_pixel;

			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
			dst[3] = src[3];
		}
	}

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

	rc = snd_pcm_open(&sound->pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);

	if (rc < 0) {
		fprintf(stderr, "Cannot open device: %s\n", snd_strerror(rc));
		return rc;
	}

	snd_pcm_hw_params_alloca(&sound->parameters);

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
	rc = snd_pcm_hw_params(sound->pcm, sound->parameters);
	if (rc < 0) return rc;

	rc = snd_pcm_prepare(sound->pcm);
	if (rc < 0) return rc;

	return 0;
}

// ALSA pleasantly clicks in the ears even with pulseaudio installed
// probably should constantly fill the sound buffer with zeros 
internal int32 play_sine_wave(alsa_stream *sound, float frequency, float seconds) {

	const uint32 sample_rate = sound->rate;
	const int32 frames_per_buffer = 1024;
	const double amplitude = 16000.0 / 5.0;
	int16 buffer[frames_per_buffer * sound->channels];
	float phase = sound->last_phase;
	float phase_step = (float)((2.0 * PI * frequency) / (int32)sample_rate);

	// printf("%f\n", sin(phase));

	uint32 total_frames = (uint32)(seconds * sample_rate);
	uint32 frames_left = total_frames;

	while (frames_left > 0) {
		int32 frames_to_write = (frames_left > (uint32)frames_per_buffer) ? frames_per_buffer : (int)frames_left;

		for (int i = 0; i < frames_to_write; ++i) {
			int16 sample = (int16)(sin(phase) * amplitude);
			
			for (int ch = 0; ch < sound->channels; ++ch) {
				buffer[i * sound->channels + ch] = sample;
			}

			phase += phase_step;

			if (phase >= 2.0 * PI) {
				phase -= 2.0 * PI;
			}
		}

		snd_pcm_sframes_t written = snd_pcm_writei(sound->pcm, buffer, frames_to_write);
		if (written < 0) {
			written = snd_pcm_recover(sound->pcm, (int32)written, 0);
			if (written < 0) {
				fprintf(stderr, "audio write failed: %s\n", snd_strerror((int32)written));
				return (int32)written;
			}
			continue;
		}

		frames_left -= (uint32)written;
	}

	sound->last_phase = phase;
	return 0;
}

void startup_sound(alsa_stream sound) {

	play_sine_wave(&sound, 164.81380, 0.07);
	play_sine_wave(&sound, 464.81380, 0.07);
	play_sine_wave(&sound, 864.81380, 0.07);
	play_sine_wave(&sound, 1000.8138, 0.07);
	play_sine_wave(&sound, 1400.8138, 0.07);
	play_sine_wave(&sound, 0.0, 0.1);
}

int main() {

	source_image source_image = {};
	display_image display_image = {};
	alsa_stream sound = {};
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
	int initial_width = 800;
	int initial_height= 500;
	display_image.width = initial_width;
	display_image.height = initial_height;
	int XOffSet = 0; 
	int YOffSet = 0;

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

	XStoreName(display_image.display, display_image.window, welcome_string);

	XSizeHints* sizeHints = XAllocSizeHints();
	sizeHints->flags = PMinSize;
	sizeHints->min_width = 500;
	sizeHints->min_height = 300;
	XSetNormalHints(display_image.display, display_image.window, sizeHints);
	XFree(sizeHints);

	if (!create_source_image(&source_image, &display_image,
				initial_width, initial_height)) { // initial call with max screen resolution (SCREEN_WIDTH, SCREEN_HEIGHT)
								// allocates a chunk big enough to eliminate mmap and munmap 
								// syscalls on resize with only brk left
								// but lacks performance
		fprintf(stderr, "\nFailed to create initial image\n");
		// goto cleanup;
	}

	if (init_sound(&sound) == 0) {
		startup_sound(sound);
	}

	#if defined(DEBUG)

		uint64 last_counter;
		performance_counter(&last_counter);
		int64 last_cycle_count = __rdtsc();
	#endif

	resize_destination_image(&source_image, &display_image, display_image.width, display_image.height);

	while (is_running) {
		
		main_loop_render(&source_image, &display_image, XOffSet, YOffSet);
		XFlush(display_image.display);
		XOffSet++;

		if (XOffSet == 256) {
			XOffSet -= 256;
		}

		if (XPending(display_image.display)) {
			XEvent event;
			XNextEvent(display_image.display, &event);

			/* TODO:: Write separate functions to reduce the size of a switch statement if that's possible ;( */
			switch (event.type) {

				case (ConfigureNotify): {
					int current_width = event.xconfigure.width;
					int current_height = event.xconfigure.height;
			    
					if (current_width != display_image.width || current_height != display_image.height) {
						resize_destination_image(&source_image, &display_image, current_width, current_height);
						XSync(display_image.display, False);
					}
					    
				} break;

				case (Expose): {
				} break;

				// need a workaround for X11 events message queue
				case (KeyPress): {
					KeySym keysym;
					char keybuf[16];
					XLookupString(&event.xkey, keybuf, sizeof(keybuf), &keysym, NULL);

					switch (keysym) {

						case (XK_Escape): {
							goto cleanup;
							break;

						} break;

						case (XK_F11): {
							if (!is_fullscreen) {
								XMoveResizeWindow(display_image.display, display_image.window, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
								resize_destination_image(&source_image, &display_image, SCREEN_WIDTH, SCREEN_HEIGHT);
								is_fullscreen = True;
								XSync(display_image.display, False);
							}
						} break;

						case (XK_w): {
							XOffSet+= 10;
							YOffSet++;
							// printf("press\n");
							play_sine_wave(&sound, 220.24930, 0.09);
						} break;

						case (XK_1): {
							play_sine_wave(&sound, 261.6256, 0.09);
						} break;

						case (XK_2): {
							play_sine_wave(&sound, 293.6648, 0.09);
						} break;

						case (XK_3): {
							play_sine_wave(&sound, 329.6276, 0.09);
						} break;

						case (XK_4): {
							play_sine_wave(&sound, 349.2282, 0.09);
						} break;

						case (XK_5): {
							play_sine_wave(&sound, 391.9954, 0.09);
						} break;

						case (XK_6): {
							play_sine_wave(&sound, 440.0000, 0.09);
						} break;

						case (XK_7): {
							play_sine_wave(&sound, 493.8833, 0.09);
						} break;

						case (XK_8): {
							play_sine_wave(&sound, 523.2511, 0.09);
						} break;

						case (XK_W): {
						} break;

						case (XK_a): {
						} break;

						case (XK_A): {
						} break;

						case (XK_s): {
						} break;

						case (XK_S): {
						} break;

						case (XK_d): {
						} break;

						case (XK_D): {
						} break;
					}

				 case (KeyRelease): {
					
					

					case (XK_w): {
						// printf("release\n");
					} break;

					case (XK_W): {
					} break;

					case (XK_a): {
					} break;

					case (XK_A): {
					} break;

					case (XK_s): {
					} break;

					case (XK_S): {
					} break;

					case (XK_d): {
					} break;

					case (XK_D): {
					} break;
				}


				} break;

				case (DestroyNotify): {
					goto cleanup;
				} break;

				case FocusIn: {
					XSetInputFocus(display_image.display, display_image.window, RevertToParent, CurrentTime);
				} break;

				default: {

				} break;
			}	 
			
		}	 

		#if defined(DEBUG)

			uint64 end_counter;
			performance_counter(&end_counter);
			int64 end_cycle_count = __rdtsc();

			int64 counter_elapsed = end_counter - last_counter;
			int64 cycles_elapsed = last_cycle_count - end_cycle_count;

			int32 MS_per_frame = (1000*counter_elapsed) / COUNTER_FREQUENCY;
			int32 FPS = COUNTER_FREQUENCY / counter_elapsed; 
			uint32 MCPF = (int32)(cycles_elapsed / (1000 * 1000)) * -1;


			printf("MS/frame: %d   FPS: %d   Mcycles/sec: %d\n", MS_per_frame, FPS, MCPF);
			last_counter = end_counter;
			last_cycle_count = end_cycle_count;
		#endif


	}	 

	cleanup:
		XDestroyImage(source_image.image);
		XDestroyImage(display_image.image);
		XFreeGC(display_image.display, display_image.gc);
		XDestroyWindow(display_image.display, display_image.window);
		XCloseDisplay(display_image.display);
		return 0;  
}
