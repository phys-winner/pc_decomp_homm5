/* Native audio for Tribes of the East: FMOD 3.75's own output driver and the
 * OGG video player's sound buffers on AAudio, without the DirectSound
 * emulation (dsound.c stays for Heroes V 1.6, Hammers of Fate and the
 * debug.homm5.audio=dsound fallback). Wiki note 25. */
#ifndef H5_AUDIO_NATIVE_H
#define H5_AUDIO_NATIVE_H
#include <stdint.h>

/* audio_native.c: the FIFO in guest memory and the AAudio stream that drains it. */
void void_audio_configure(int low_latency, int urgent);
/* Loading-screen progress draw and its renderer's present, under the guest machine. */
void void_audio_loading_frame(void);
void void_audio_frame_presented(void);
/* Opens the output at the device's rate within [min_rate, max_rate]; returns the
 * FIFO's rate. Call on a guest thread that holds the machine. */
uint32_t void_audio_open(uint32_t min_rate, uint32_t max_rate);
void void_audio_close(void);
/* The producer: waits (machine released) up to timeout_ms for the FIFO to fall
 * below its low-water mark; returns 1 when it wants PCM. */
int void_audio_wait(uint32_t timeout_ms);           /* 2 when demand followed a long wait for the guest machine */
uint32_t void_audio_want(void);                  /* frames up to the high-water mark, whole 16-frame blocks */
uint32_t void_audio_room(void);                  /* free frames, whole 16-frame blocks */
uint32_t void_audio_region(uint32_t *guest, uint32_t frames);
void void_audio_commit(uint32_t frames);
uint32_t void_audio_pending_ms(void);
uint32_t void_audio_rate(void);
void void_audio_wake(void);
void void_audio_producer_stopped(void);
/* The producer gives the machine away mid-block: poke its holder until it comes back. */
void void_audio_urgent_begin(void);
void void_audio_urgent_end(void);
void void_audio_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* android_main.c: the activity's pause epoch (bit 0: paused). */
uint64_t void_audio_pause_state(void);

/* fmod_output.c */
void void_fmod_output_init(void);
int void_fmod_output_native(void);

/* video_sound.c: the sound device FMOD's output handle gives the video player. */
uint32_t void_video_sound_device(void);
#endif
