/* Audio mixing, tested with no sound device at all.
 *
 * The device is not the point here: the question is whether a queued tone
 * turns into non-zero samples in the buffer that gets written. tone_render is
 * the only thing between the queue and the PCM, so driving it directly and
 * looking at the bytes answers that without ALSA, PulseAudio or a speaker
 * being involved.
 */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

static int failures = 0;
static void check(const char *w, int ok) {
	if (!ok) failures++;
	printf("  %-54s %s\n", w, ok ? "PASS" : "FAIL");
}

/* Find the peak absolute sample in one rendered buffer. */
static int peak_of(const int16 *buf, int frames, int channels) {
	int peak = 0;
	for (int i = 0; i < frames * channels; ++i) {
		int v = buf[i] < 0 ? -buf[i] : buf[i];
		if (v > peak) peak = v;
	}
	return peak;
}

int main(void) {
	alsa_stream s = {};
	s.channels = 2;
	s.rate     = 96000;
	/* play_sine_wave only checks this for NULL; the feeder never dereferences
	   it in this test because we call tone_render, not the thread. */
	s.pcm      = (snd_pcm_t *)(uintptr_t)1;

	const int frames = frames_per_buffer;

	printf("A QUEUED TONE TURNS INTO SAMPLES\n");
	{
		alsa_stream t = s;
		tone_request req = { 261.6256f, 0 };
		req.frames = (uint32)(0.09 * t.rate);          /* 90ms, as key 1 plays */
		t.queue[t.queue_tail] = req;
		t.queue_tail = (t.queue_tail + 1) % tone_queue_length;

		int16 buf[frames_per_buffer * 2];
		int nonzero_buffers = 0;
		int peak = 0;
		int buffers_needed = (int)((req.frames + frames - 1) / frames) + 2;

		for (int i = 0; i < buffers_needed; ++i) {
			memset(buf, 0, sizeof buf);
			tone_render(&t, buf, frames);
			int p = peak_of(buf, frames, t.channels);
			if (p > 0) nonzero_buffers++;
			if (p > peak) peak = p;
		}

		printf("  tone 261.6Hz for %u frames, peak %d, non-silent buffers %d of %d\n",
		       req.frames, peak, nonzero_buffers, buffers_needed);
		check("the queued tone produces sound", nonzero_buffers > 0);
		check("peak reaches the configured amplitude", peak > (int)amplitude - 5);
		check("stays within int16 range", peak <= 32000);
		check("tone lasts about 90ms", nonzero_buffers >= 8 && nonzero_buffers <= 10);
		check("the tone finished", t.active.playing == false);
	}

	printf("\nSILENCE BETWEEN TONES\n");
	{
		alsa_stream t = s;
		int16 buf[frames_per_buffer * 2];
		tone_render(&t, buf, frames);
		check("an empty queue renders pure silence", peak_of(buf, frames, 2) == 0);
	}

	printf("\nTHE FADE KILLS THE EDGE CLICK\n");
	{
		alsa_stream t = s;
		tone_request req = { 440.0f, (uint32)(0.09 * t.rate) };
		t.queue[t.queue_tail] = req;
		t.queue_tail = (t.queue_tail + 1) % tone_queue_length;

		int16 first[frames_per_buffer * 2];
		memset(first, 0, sizeof first);
		tone_render(&t, first, frames);

		int16 last[frames_per_buffer * 2];
		memset(last, 0, sizeof last);
		int tail = (int)(req.frames / frames) + 1;
		for (int i = 0; i < tail; ++i) {
			memset(last, 0, sizeof last);
			tone_render(&t, last, frames);
		}

		check("first sample starts at zero, so there is no onset click",
		      first[0] == 0 && first[1] == 0);
		check("the final rendered sample is also near zero",
		      peak_of(last, frames, 2) < (int)amplitude / 2);
	}

	printf("\nPLAY_SINE_WAVE ONLY QUEUES\n");
	{
		alsa_stream t = s;
		int rc = play_sine_wave(&t, 523.2511f, 0.09f);
		check("returns success", rc == 0);
		check("it did not write anything itself", t.queue_head == 0 && t.queue_tail == 1);
		check("the request carries the right length",
		      t.queue[0].frames == (uint32)(0.09 * t.rate));
	}

	printf("\nA FULL QUEUE DROPS RATHER THAN BLOCKING\n");
	{
		alsa_stream t = s;
		for (int i = 0; i < tone_queue_length; ++i) {
			play_sine_wave(&t, 440.0f, 0.02f);
		}
		int before = (int)t.queue_dropped;
		int rc = play_sine_wave(&t, 440.0f, 0.02f);
		check("still returns success, the game loop never stalls", rc == 0);
		check("and records the drop", (int)t.queue_dropped == before + 1);
	}

	printf("\nTHE FEEDER KEEPS UP WITH REAL TIME\n");
	{
		/* This is the bug that made the number keys look dead.

		   With the ALSA buffer left uncapped, the PulseAudio plugin accepts
		   writes several times faster than real time. The feeder runs ahead of
		   the playback head and a tone pressed at wall time 4s was written at
		   stream time 15s, so nothing was heard for eleven seconds.

		   Measuring writes over a wall clock interval is the only way to catch
		   it: nothing errors, the buffer is full of valid samples, and every
		   other test here passes while it is broken.

		   Needs a real sound device, so it skips when there is none. */
		alsa_stream t = {};
		if (init_sound(&t) != 0 || !t.pcm) {
			printf("  (no sound device, skipping)\n");
		} else {
			long before = 0;
			uint64 c0, c1;
			performance_counter(&c0);

			if (sound_start_thread(&t) == 0) {
				usleep(500000);
				before = t.dbg_writes;
				performance_counter(&c1);
				shutdown_sound(&t);
			}

			real64 elapsed = (real64)(c1 - c0) / (real64)COUNTER_FREQUENCY;
			real64 audio_seconds = (real64)before * frames_per_buffer / (real64)t.rate;
			real64 ratio = audio_seconds / (elapsed > 0.001 ? elapsed : 0.001);

			printf("  %.3fs wall, %.3fs of audio written, ratio %.2f\n",
			       elapsed, audio_seconds, ratio);
			check("feeder does not run ahead of real time", ratio < 1.30);
			check("and does not fall behind either",      ratio > 0.70);
		}
	}

	printf("\n%s (%d failures)\n", failures ? "FAILURES" : "ALL PASS", failures);
	return failures != 0;
}