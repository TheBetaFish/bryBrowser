/* SPDX-License-Identifier: 0BSD */
/* Plays files that are partly broken, and does everything that a page can do
 * with them, in any order: fuzzplay SEED SECONDS FILE... Built with sanitizers,
 * by make fuzzplay; for those of threads, make fuzzplay SAN=thread. */
#include "../src/crew.h"
#include "../src/player.h"
#include "../src/speaker.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint64_t seed;

static unsigned
roll(unsigned n)
{
	seed ^= seed << 13;
	seed ^= seed >> 7;
	seed ^= seed << 17;
	return (unsigned)(seed >> 11) % n;
}

static double
moment(void)
{
	static const double odd[] = { -1, 0, 1e9, 1e30, -1e30, 0.001 };

	return roll(8) == 0 ? odd[roll(6)] : roll(4000) / 1000.0;
}

struct file { uint8_t *p; size_t n; };

static struct file
file_read(const char *name)
{
	struct file f = { malloc(1 << 22), 0 };
	int fd = open(name, O_RDONLY);
	ssize_t got;

	while (fd >= 0 && (got = read(fd, f.p + f.n, (1 << 22) - f.n)) > 0)
		f.n += (size_t)got;
	if (fd >= 0)
		close(fd);
	return f;
}

/* As the window does it, and sometimes as it never should */
static void
hear(struct voices *all)
{
	struct voice *v = &all->voice[0];
	uint64_t wrote = atomic_load(&v->wrote), read = atomic_load(&v->read),
	    drop = atomic_load(&v->drop), n = roll(6000);

	if (read < drop)
		read = drop;
	if (atomic_load(&v->on) == 0)
		n = 0;
	atomic_store(&v->read, wrote - read < n ? wrote : read + n);
	atomic_store(&v->when, speaker_now());
}

static void
play(const struct file *files, int nfiles, int news)
{
	static struct voices voices;
	struct player *p = player_new(news);
	struct { uint8_t *p; size_t n, at; int k; bool script; } src[3];
	struct playing now;
	double out[8][2];
	int64_t next;
	int nsrc = 0, i, steps = 40 + (int)roll(400), all = 1 + (int)roll(2);
	char room[64];

	memset(&voices, 0, sizeof(voices));
	for (i = 0; i < all; i++) {
		const struct file *f = &files[roll((unsigned)nfiles)];
		int bad = roll(3) == 0 ? 0 : (int)roll(20);

		src[nsrc].script = roll(3) == 0;
		src[nsrc].k = player_source(p, src[nsrc].script);
		if (src[nsrc].k < 0)
			continue;
		src[nsrc].p = malloc(f->n + 1);
		memcpy(src[nsrc].p, f->p, f->n);
		src[nsrc].n = f->n;
		src[nsrc].at = 0;
		for (; bad > 0 && f->n > 0; bad--)
			src[nsrc].p[roll(roll(2) ? (unsigned)f->n : f->n < 400 ?
			    (unsigned)f->n : 400)] = (uint8_t)roll(256);
		nsrc++;
	}
	if (roll(4) != 0)
		player_voice(p, &voices.voice[0], &voices.late);
	for (i = 0; i < steps && nsrc > 0; i++) {
		int s = (int)roll((unsigned)nsrc), k = src[s].k;
		size_t n = 1 + roll(roll(2) ? 200 : 60000);

		switch (roll(24)) {
		default:
			if (n > src[s].n - src[s].at)
				n = src[s].n - src[s].at;
			if (n == 0) {
				if (roll(3) == 0)
					src[s].script ? player_over(p, true) :
					    player_end(p, k);
				break;
			}
			player_feed(p, k, src[s].at, moment(), src[s].p +
			    src[s].at, n);
			src[s].at += n;
			if (player_back(p, k))
				src[s].at = player_where(p, k, 0) % (src[s].n +
				    1);
			break;
		case 0: player_play(p, roll(4) != 0); break;
		case 1: player_seek(p, moment()); break;
		case 2: player_rate(p, (roll(100) + 1) / 20.0, roll(2)); break;
		case 3:
			player_gain(p, roll(10) / 5.0);
			player_fit(p, roll(900), roll(700));
			break;
		case 4:
			if (src[s].script)
				player_cut(p, k);
			else
				player_clear(p, k);
			src[s].at = player_where(p, k, moment()) % (src[s].n +
			    1);
			break;
		case 5: player_shift(p, k, moment(), 0, moment(), roll(2));
			break;
		case 6: player_remove(p, k, moment(), moment()); break;
		case 7: player_over(p, roll(2)); break;
		case 8: player_length(p, moment()); break;
		case 9: player_tail(p, k, src[s].n, src[s].p + src[s].n / 2,
			    src[s].n / 2); break;
		case 10:
			player_ranges(p, (int)roll(3) - 1 < nsrc ? -1 : k, out,
			    8);
			player_has(p, moment());
			player_first(p);
			player_wants(p, k);
			player_shifted(p, k);
			break;
		case 11:
			player_voice(p, roll(2) ? &voices.voice[0] : NULL,
			    &voices.late);
			break;
		}
		hear(&voices);
		player_work(p, &now, &next);
		if (player_shot(p) != NULL) {
			const struct shot *z = player_shot(p);

			if (z->fit_w > 0 && z->fit[(size_t)z->fit_w * (size_t)
			    z->fit_h - 1] >> 24 != 255)
				abort();

			if (z->px[(size_t)z->w * (size_t)z->h - 1] >> 24 != 255)
				abort();
		}
		if (roll(6) == 0)
			usleep(roll(3000));
		while (read(news - 1, room, sizeof(room)) > 0)
			;
	}
	player_free(p);
	for (i = 0; i < nsrc; i++)
		free(src[i].p);
}

int
main(int argc, char **argv)
{
	struct file *files = calloc((size_t)argc, sizeof(*files));
	int64_t end;
	int fd[2], i;
	long rounds = 0;

	if (argc < 4)
		return 2;
	crew_look();
	seed = strtoull(argv[1], NULL, 10) * 0x9e3779b97f4a7c15u + 1;
	end = now_ms() + atoi(argv[2]) * 1000;
	for (i = 3; i < argc; i++)
		files[i - 3] = file_read(argv[i]);
	if (pipe(fd) != 0 || fd[1] != fd[0] + 1)
		return 2;
	fcntl(fd[0], F_SETFL, O_NONBLOCK);
	fcntl(fd[1], F_SETFL, O_NONBLOCK);
	while (now_ms() < end) {
		play(files, argc - 3, fd[1]);
		rounds++;
	}
	for (i = 3; i < argc; i++)
		free(files[i - 3].p);
	free(files);
	printf("%ld rounds, all fine\n", rounds);
	return 0;
}
