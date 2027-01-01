/* SPDX-License-Identifier: 0BSD */
/* All of the sound in a file at once */
#ifndef SOUNDFILE_H
#define SOUNDFILE_H

#include <stddef.h>
#include <stdint.h>

struct sounds {
	int channels, length;	/* 0: there's nothing that can be played */
	float *s[8];
};
/* Rate: so many moments in a second are wanted. */
void sound_file(const uint8_t *data, size_t n, double rate,
    struct sounds *to);
void sounds_free(struct sounds *s);

#endif
