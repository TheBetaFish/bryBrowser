/* SPDX-License-Identifier: 0BSD */
/* AV1: transforms of so many numbers, for av1tx.c, which includes this once for
 * 16 bits and once for 32: V is what has them, NAME gives each its own names,
 * TURN, CROSS and SUM4 do the arithmetic. Section 7.13.2 of the specification.
 */

/* One of its steps; the last has q = n3. */
INLINE void
NAME(cosine_step)(V *t, const int n, const int q, RANGE r)
{
	const int n0 = 1 << n, n1 = n0 >> 1, n2 = n0 >> 2, part = 4 * q;
	const bool last = 2 * q == n2;
	const int parts = last ? 1 : n2 / part, each = last ? q : 2 * q;
	int i, j;

	(void)r;
	UNROLL
	for (i = 0; i < parts; i++)
		UNROLL
		for (j = 0; j < each; j++)
			TURN(t, n0 - 1 - q - part * i - j, n1 + q + part * i +
			    j, 64 - backwards(n2 / (2 * q) + i) + (j >= q ? 64 :
			    0), true);
	if (last)
		return;
	UNROLL
	for (i = 0; i < 2 * parts; i++)
		UNROLL
		for (j = 0; j < each; j++)
			CROSS(t, n1 + part * i + j, n1 + part * i + part - 1 -
			    j, i & 1, r);
}

/* The numbers from half of 1 << n on, after those below are done */
INLINE void
NAME(cosine_round)(V *t, const int n, RANGE r)
{
	const int n0 = 1 << n, n1 = n0 >> 1, n2 = n0 >> 2;
	int i;

	UNROLL
	for (i = 0; i < n2; i++)
		TURN(t, n1 + i, n0 - 1 - i, 64 - backwards(n1 + i), false);
	UNROLL
	for (i = 0; i < n2; i++)
		CROSS(t, n1 + 2 * i, n1 + 2 * i + 1, i & 1, r);
	NAME(cosine_step)(t, n, 1, r);
	if (n > 3)
		NAME(cosine_step)(t, n, 2, r);
	if (n > 4)
		NAME(cosine_step)(t, n, 4, r);
	if (n > 5)
		NAME(cosine_step)(t, n, 8, r);
	UNROLL
	for (i = 0; i < n1; i++)
		CROSS(t, i, n0 - 1 - i, false, r);
}

INLINE void
NAME(cosines)(V *t, const int n, RANGE r)
{
	V c[64];
	int i;

	UNROLL
	for (i = 0; i < 1 << n; i++)
		c[i] = t[backwards(i) >> (6 - n)];
	TURN(c, 0, 1, 32, true);
	TURN(c, 2, 3, 48, false);
	CROSS(c, 0, 3, false, r);
	CROSS(c, 1, 2, false, r);
	if (n > 2)
		NAME(cosine_round)(c, 3, r);
	if (n > 3)
		NAME(cosine_round)(c, 4, r);
	if (n > 4)
		NAME(cosine_round)(c, 5, r);
	if (n > 5)
		NAME(cosine_round)(c, 6, r);
	memcpy(t, c, sizeof(V) << n);
}

INLINE void
NAME(sines_4)(V *t)
{
	V a = t[0], b = t[1], c = t[2], d = t[3];

	t[0] = SUM4(a, b, c, d, 1321, 3344, 3803, 2482);
	t[1] = SUM4(a, b, c, d, 2482, 3344, -1321, -3803);
	t[2] = SUM4(a, b, c, d, 3344, 0, -3344, 3344);
	t[3] = SUM4(a, b, c, d, 3803, -3344, 2482, -1321);
}

/* 8 or 16 */
INLINE void
NAME(sines)(V *t, const int n, RANGE r)
{
	const int n0 = 1 << n;
	int i, j, k;
	V c[16];

	(void)r;
	UNROLL
	for (i = 0; i < n0; i++)
		c[i] = t[i & 1 ? i - 1 : n0 - 1 - i];
	UNROLL
	for (i = 0; i < n0 / 2; i++)
		TURN(c, 2 * i, 2 * i + 1, (n == 3 ? 60 : 62) - (n == 3 ? 16 : 8)
		    * i, true);
	UNROLL
	for (i = 0; i < n0 / 2; i++)
		CROSS(c, i, n0 / 2 + i, false, r);
	if (n == 4) {
		UNROLL
		for (i = 0; i < 2; i++) {
			TURN(c, 8 + 2 * i, 9 + 2 * i, 56 - 32 * i, true);
			TURN(c, 13 + 2 * i, 12 + 2 * i, 8 + 32 * i, true);
		}
		UNROLL
		for (i = 0; i < 4; i++)
			UNROLL
			for (j = 0; j < 2; j++)
				CROSS(c, 8 * j + i, 4 + 8 * j + i, false, r);
	}
	UNROLL
	for (k = 0; k < n0 / 8; k++) {
		TURN(c, 4 + 8 * k, 5 + 8 * k, 48, true);
		TURN(c, 7 + 8 * k, 6 + 8 * k, 16, true);
	}
	UNROLL
	for (k = 0; k < n0 / 4; k++) {
		CROSS(c, 4 * k, 2 + 4 * k, false, r);
		CROSS(c, 1 + 4 * k, 3 + 4 * k, false, r);
	}
	UNROLL
	for (k = 0; k < n0 / 4; k++)
		TURN(c, 2 + 4 * k, 3 + 4 * k, 32, true);
	UNROLL
	for (i = 0; i < n0; i++) {
		const int g = i ^ i >> 1;

		t[i] = c[backwards(g) >> (6 - n)];
		if (i & 1)
			t[i] = LESS(t[i]);
	}
}

/* kind: 0 cosines, 1 sines */
static void
NAME(line)(V *t, int kind, int n, RANGE r)
{
	switch (n * 2 + kind) {
	case 4: NAME(cosines)(t, 2, r); break;
	case 5: NAME(sines_4)(t); break;
	case 6: NAME(cosines)(t, 3, r); break;
	case 7: NAME(sines)(t, 3, r); break;
	case 8: NAME(cosines)(t, 4, r); break;
	case 9: NAME(sines)(t, 4, r); break;
	case 10: NAME(cosines)(t, 5, r); break;
	case 12: NAME(cosines)(t, 6, r); break;
	}
}
