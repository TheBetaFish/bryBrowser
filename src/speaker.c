/* SPDX-License-Identifier: 0BSD */
#include "speaker.h"
#include "base.h"

#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <sys/soundcard.h>
#endif

enum { PART = 480 };			/* it's mixed in hundredths */
enum { REST = 300 };			/* and so many without any sound end
					 * it */

struct ring {
	struct ring *next;
	struct voices *v;
	/* A page could change what's in there, so this is what counts. */
	uint64_t read[VOICES];
	float gain[VOICES];
	_Atomic int64_t heard;		/* when there was sound, or 0 */
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t more = PTHREAD_COND_INITIALIZER;
static struct ring *rings;
static bool begun, woken;

int64_t
speaker_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void
pause_until(int64_t when)
{
	int64_t now = speaker_now();
	struct timespec t;

	if (when <= now)
		return;
	t.tv_sec = (time_t)((when - now) / 1000000);
	t.tv_nsec = (long)((when - now) % 1000000) * 1000;
	nanosleep(&t, NULL);
}

/* ---- What plays it ---- */

static int out = -1;
static int64_t failed;			/* when it didn't work, or 0 */
static int64_t late;

#ifdef __FreeBSD__

static bool
device_open(void)
{
	/* Each part has 2048 bytes, a bit more than a hundredth of a second;
	 * and there are 5. */
	int parts = 5 << 16 | 11, format = AFMT_S16_NE, two = 2,
	    rate = SPEAKER_RATE;

	/* It doesn't wait for a device that somebody else has. */
	out = open("/dev/dsp", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
	if (out < 0)
		return false;
	fcntl(out, F_SETFL, 0);
	ioctl(out, SNDCTL_DSP_SETFRAGMENT, &parts);
	if (ioctl(out, SNDCTL_DSP_SETFMT, &format) != 0 || format !=
	    AFMT_S16_NE || ioctl(out, SNDCTL_DSP_CHANNELS, &two) != 0 || two !=
	    2 || ioctl(out, SNDCTL_DSP_SPEED, &rate) != 0 || abs(rate -
	    SPEAKER_RATE) > 500) {
		close(out);
		out = -1;
		return false;
	}
	return true;
}

static void
device_close(void)
{
	if (out >= 0)
		close(out);
	out = -1;
}

static bool
device_play(float s[PART][2])
{
	int16_t v[PART][2];
	const char *p = (const char *)v;
	size_t left = sizeof(v);
	int i, waits;

	for (i = 0; i < PART; i++) {
		v[i][0] = (int16_t)lrintf(s[i][0] * 32767);
		v[i][1] = (int16_t)lrintf(s[i][1] * 32767);
	}
	while (left > 0) {
		ssize_t n = write(out, p, left);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		p += n;
		left -= (size_t)n;
	}
	if (ioctl(out, SNDCTL_DSP_GETODELAY, &waits) == 0 && waits >= 0)
		late = (int64_t)waits / 4 * 1000000 / SPEAKER_RATE;
	return true;
}

#else

/* The system's own program gets it through a pipe: there are several ways that
 * systems play sound, and each has one of these. */
static pid_t child = -1;

static bool
device_open(void)
{
	static const char *const all[][8] = {
		{ "/usr/bin/pacat", "--raw", "--format=float32ne",
		    "--rate=48000", "--channels=2", "--latency-msec=50",
		    "--client-name=bryBrowser" },
		{ "/usr/bin/aplay", "-q", "-traw", "-fFLOAT_LE", "-r48000",
		    "-c2", "-B80000" },
		{ "/usr/bin/pw-cat", "--playback", "--raw", "--format=f32",
		    "--rate=48000", "--channels=2", "--latency=50ms", "-" },
	};
	const char *own = getenv("BRYBROWSER_SOUND"), *args[9] = { NULL };
	int fd[2], i, k;

	if (own != NULL)
		args[0] = own;
	else {
		for (i = 0; i < COUNT(all) && access(all[i][0], X_OK) != 0; i++)
			;
		if (i == COUNT(all))
			return false;
		for (k = 0; k < 8; k++)
			args[k] = all[i][k];
	}
	if (pipe(fd) != 0)
		return false;
	fcntl(fd[1], F_SETFD, FD_CLOEXEC);
#ifdef F_SETPIPE_SZ
	/* What waits in there comes late. */
	fcntl(fd[1], F_SETPIPE_SZ, 4096);
#endif
	child = fork();
	if (child == 0) {
		dup2(fd[0], 0);
		k = open("/dev/null", O_WRONLY);
		if (k >= 0) {
			dup2(k, 1);
			dup2(k, 2);
		}
		for (i = 3; i < 4096; i++)
			close(i);
		signal(SIGPIPE, SIG_DFL);
		execv(args[0], (char *const *)(uintptr_t)args);
		_exit(1);
	}
	close(fd[0]);
	if (child < 0) {
		close(fd[1]);
		return false;
	}
	out = fd[1];
	late = 70000;
	return true;
}

static void
device_close(void)
{
	int i;

	if (out >= 0)
		close(out);
	out = -1;
	/* It ends when it has played the rest; or it hangs. */
	for (i = 0; child > 0 && i < 100 && waitpid(child, NULL, WNOHANG) ==
	    0; i++)
		pause_until(speaker_now() + 10000);
	if (child > 0 && i == 100) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
	}
	child = -1;
}

static bool
device_play(float s[PART][2])
{
	const char *p = (const char *)s;
	size_t left = PART * sizeof(*s);

	while (left > 0) {
		ssize_t n = write(out, p, left);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		p += n;
		left -= (size_t)n;
	}
	return true;
}

#endif

/* ---- Mixing ---- */

/* Adds what this voice has. True if it's on; loud is set if it can be heard. */
static bool
voice_mix(struct ring *r, int i, float mix[PART][2], bool *loud)
{
	struct voice *v = &r->v->voice[i];
	uint64_t drop, there, read = r->read[i];
	uint32_t g;
	float gain, step, s;
	int n, k, c;

	drop = atomic_load_explicit(&v->drop, memory_order_acquire);
	there = atomic_load_explicit(&v->wrote, memory_order_acquire);
	if (drop > read)
		read = drop;
	if (!atomic_load(&v->on)) {
		if (read != r->read[i]) {
			r->read[i] = read;
			atomic_store(&v->read, read);
		}
		return false;
	}
	n = there <= read ? 0 : there - read > PART ? PART : (int)(there -
	    read);
	g = atomic_load(&v->gain);
	/* It doesn't click when it's made louder. */
	gain = r->gain[i];
	step = ((float)(g > 65536 ? 65536 : g) / 65536 - gain) / PART;
	if (g > 0 || gain > 0) {
		for (k = 0; k < n; k++, gain += step)
			for (c = 0; c < 2; c++) {
				s = v->s[(read + (uint64_t)k) % VOICE_ROOM][c];
				/* That's false for what isn't a number, too. */
				if (s > -8 && s < 8)
					mix[k][c] += s * gain;
			}
		*loud = *loud || n > 0;
	}
	r->gain[i] += step * PART;
	r->read[i] = read + (uint64_t)n;
	atomic_store(&v->when, speaker_now());
	atomic_store_explicit(&v->read, r->read[i], memory_order_release);
	return true;
}

static void *
play(void *none)
{
	float mix[PART][2];
	int64_t next = 0, now;
	int quiet = 0, i, k;
	bool on, loud;
	struct ring *r;

	for (;;) {
		memset(mix, 0, sizeof(mix));
		on = false;
		pthread_mutex_lock(&lock);
		for (r = rings; r != NULL; r = r->next) {
			loud = false;
			for (i = 0; i < VOICES; i++)
				on |= voice_mix(r, i, mix, &loud);
			atomic_store(&r->v->late, late);
			now = loud ? speaker_now() : atomic_load(&r->heard);
			atomic_store(&r->heard, now);
			if (loud)
				quiet = 0;
		}
		if (!on && out < 0) {
			while (!woken)
				pthread_cond_wait(&more, &lock);
			woken = false;
			pthread_mutex_unlock(&lock);
			next = 0;
			quiet = REST;
			continue;
		}
		pthread_mutex_unlock(&lock);
		for (i = 0; i < PART; i++)
			for (k = 0; k < 2; k++)
				mix[i][k] = fmaxf(fminf(mix[i][k], 1), -1);
		if (quiet >= REST && out >= 0) {
			device_close();
			late = 0;
		}
		now = speaker_now();
		if (quiet == 0 && out < 0 && (failed == 0 || now - failed >
		    5000000))
			failed = device_open() ? 0 : now;
		if (quiet < REST)
			quiet++;
		if (out >= 0) {
			if (device_play(mix)) {
				next = 0;
				continue;
			}
			device_close();
			late = 0;
			failed = speaker_now();
		}
		/* Without anything that plays it, time goes on as well. */
		if (next == 0 || next < now - 100000)
			next = now;
		next += PART * 1000000 / SPEAKER_RATE;
		pause_until(next);
	}
	return none;
}

/* ---- For the window ---- */

void
speaker_add(struct voices *v)
{
	struct ring *r = xcalloc(1, sizeof(*r));
	pthread_attr_t apart;
	pthread_t t;

	r->v = v;
	pthread_mutex_lock(&lock);
	r->next = rings;
	rings = r;
	if (!begun) {
		pthread_attr_init(&apart);
		pthread_attr_setdetachstate(&apart, PTHREAD_CREATE_DETACHED);
		begun = pthread_create(&t, &apart, play, NULL) == 0;
		pthread_attr_destroy(&apart);
	}
	pthread_mutex_unlock(&lock);
}

void
speaker_drop(struct voices *v)
{
	struct ring **at, *r;

	pthread_mutex_lock(&lock);
	for (at = &rings; (r = *at) != NULL && r->v != v; at = &r->next)
		;
	if (r != NULL) {
		*at = r->next;
		free(r);
	}
	pthread_mutex_unlock(&lock);
	munmap(v, sizeof(*v));
}

void
speaker_wake(void)
{
	pthread_mutex_lock(&lock);
	woken = true;
	pthread_cond_signal(&more);
	pthread_mutex_unlock(&lock);
}

bool
speaker_plays(const struct voices *v)
{
	struct ring *r;
	int64_t t = 0;

	pthread_mutex_lock(&lock);
	for (r = rings; r != NULL; r = r->next)
		if (r->v == v)
			t = atomic_load(&r->heard);
	pthread_mutex_unlock(&lock);
	return t != 0 && speaker_now() - t < 500000;
}
