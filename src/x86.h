/* SPDX-License-Identifier: 0BSD */
/* Writing down instructions of amd64: for jsfast.c and wasmfast.c. Whoever
 * includes this says what OUT is, something that has these:
 *	uint8_t *p, *end;	where the next one goes
 *	bool full; */
#ifndef X86_H
#define X86_H

#include <string.h>

enum { AX, CX, DX, BX, SP, BP, SI, DI };	/* and 8 to 15 */
enum {
	P66 = 1 << 24, PF3 = 2 << 24, PF2 = 3 << 24, W = 1 << 26,
	B8 = 1 << 27,		/* the register is a byte */
	LOAD = 0x8b | W, STORE = 0x89 | W, LOAD32 = 0x8b, STORE32 = 0x89,
	STORE16 = 0x89 | P66, STORE8 = 0x88 | B8,
	LEA = 0x8d | W, CMP = 0x3b | W, CMP32 = 0x3b, TEST = 0x85 | W,
	TEST32 = 0x85, TEST8 = 0x84 | B8, ADD = 0x03 | W, SUB = 0x2b | W,
	ADD32 = 0x03, AND32 = 0x23, OR32 = 0x0b, XOR32 = 0x33, SUB32 = 0x2b,
	IMUL32 = 0x0faf, MOVE_IF_0 = 0x0f44,
	ZERO8 = 0x0fb6, ZERO16 = 0x0fb7, SIGN8 = 0x0fbe, SIGN16 = 0x0fbf,
	LOADSD = PF2 | 0x0f10, STORESD = PF2 | 0x0f11, LOADSS = PF3 | 0x0f10,
	STORESS = PF3 | 0x0f11, MOVEX = 0x0f28,
	ADDSD = PF2 | 0x0f58, MULSD = PF2 | 0x0f59, SUBSD = PF2 | 0x0f5c,
	MINSD = PF2 | 0x0f5d, DIVSD = PF2 | 0x0f5e, MAXSD = PF2 | 0x0f5f,
	SQRTSD = PF2 | 0x0f51, COMPARE = P66 | 0x0f2e, XORPS = 0x0f57,
	ANDPS = 0x0f54, ORPS = 0x0f56,
	INT2D = PF2 | 0x0f2a, D2INT = PF2 | 0x0f2c, D2F = PF2 | 0x0f5a,
	F2D = PF3 | 0x0f5a, G2X = P66 | W | 0x0f6e, X2G = P66 | W | 0x0f7e,
	ROUNDSD = P66 | 0x0f3a0b,
};
/* With a number behind them */
enum { I_ADD, I_OR, I_AND = 4, I_SUB, I_XOR, I_CMP };
enum { I_SHL = 4, I_SHR, I_SAR = 7 };
/* Conditions */
enum { IF_O, IF_B = 2, IF_AE, IF_E, IF_NE, IF_BE, IF_A, IF_S, IF_P = 10, IF_NP,
	IF_L, IF_GE, IF_LE, IF_G,
	IF_SAME, IF_DIFFER };	/* two doubles: also not NaN; or NaN */

struct mem { int base, index, scale; int32_t off; };
#define M(base, off) ((struct mem){ base, -1, 0, (int32_t)(off) })
#define MX(base, index, scale, off) ((struct mem){ base, index, scale, \
	(int32_t)(off) })

static inline void
byte(OUT *m, int b)
{
	if (m->p < m->end)
		*m->p++ = (uint8_t)b;
	else
		m->full = true;
}

static inline void
four(OUT *m, int32_t v)
{
	int i;

	for (i = 0; i < 4; i++)
		byte(m, (uint32_t)v >> (8 * i) & 255);
}

static inline void
opcode(OUT *m, int op, int reg, int index, int base)
{
	static const uint8_t before[] = { 0, 0x66, 0xf3, 0xf2 };
	int rex = (op & W ? 8 : 0) | (reg & 8 ? 4 : 0) | (index & 8 ? 2 : 0) |
	    (base & 8 ? 1 : 0);

	if (op >> 24 & 3)
		byte(m, before[op >> 24 & 3]);
	if (rex != 0 || (op & B8 && reg >= 4))
		byte(m, 0x40 | rex);
	if (op & 0xff0000)
		byte(m, op >> 16 & 255);
	if (op & 0xffff00)
		byte(m, op >> 8 & 255);
	byte(m, op & 255);
}

/* With two registers */
static inline void
rr(OUT *m, int op, int reg, int other)
{
	opcode(m, op, reg, 0, other);
	byte(m, 0xc0 | (reg & 7) << 3 | (other & 7));
}

/* With a register and memory */
static inline void
rm(OUT *m, int op, int reg, struct mem a)
{
	int mod = a.off == 0 && (a.base & 7) != BP ? 0 : a.off >= -128 &&
	    a.off < 128 ? 1 : 2;

	opcode(m, op, reg, a.index > 0 ? a.index : 0, a.base);
	if (a.index >= 0 || (a.base & 7) == SP) {
		byte(m, mod << 6 | (reg & 7) << 3 | 4);
		byte(m, a.scale << 6 | (a.index >= 0 ? a.index & 7 : 4) << 3 |
		    (a.base & 7));
	} else
		byte(m, mod << 6 | (reg & 7) << 3 | (a.base & 7));
	if (mod == 1)
		byte(m, a.off & 255);
	else if (mod == 2)
		four(m, a.off);
}

/* With a register and a number. w: W or 0 */
static inline void
ri(OUT *m, int w, int what, int r, int32_t v)
{
	bool few = v >= -128 && v < 128;

	rr(m, (few ? 0x83 : 0x81) | w, what, r);
	if (few)
		byte(m, v & 255);
	else
		four(m, v);
}

static inline void
mi(OUT *m, int w, int what, struct mem a, int32_t v)
{
	bool few = v >= -128 && v < 128;

	rm(m, (few ? 0x83 : 0x81) | w, what, a);
	if (few)
		byte(m, v & 255);
	else
		four(m, v);
}

/* A byte in memory with a number: compare, or test its bits */
static inline void
cmp8(OUT *m, struct mem a, int v)
{
	rm(m, 0x80, I_CMP, a);
	byte(m, v);
}

static inline void
test8(OUT *m, struct mem a, int v)
{
	rm(m, 0xf6, 0, a);
	byte(m, v);
}

static inline void
shift(OUT *m, int w, int what, int r, int by)
{
	rr(m, 0xc1 | w, what, r);
	byte(m, by);
}

/* A number into a register */
static inline void
put(OUT *m, int r, uint64_t v)
{
	bool wide = v > UINT32_MAX;

	if (wide || r & 8)
		byte(m, 0x40 | (wide ? 8 : 0) | r >> 3);
	byte(m, 0xb8 | (r & 7));
	four(m, (int32_t)(uint32_t)v);
	if (wide)
		four(m, (int32_t)(uint32_t)(v >> 32));
}

static inline void
put_ptr(OUT *m, int r, const void *p)
{
	put(m, r, (uintptr_t)p);
}

/* Jumps give where their distance is, for later. */
static inline uint8_t *
jump(OUT *m)
{
	byte(m, 0xe9);
	four(m, 0);
	return m->p - 4;
}

static inline uint8_t *
jump_if(OUT *m, int cond)
{
	byte(m, 0x0f);
	byte(m, 0x80 | cond);
	four(m, 0);
	return m->p - 4;
}

static inline void
aim(OUT *m, uint8_t *from, const uint8_t *to)
{
	int32_t by = (int32_t)(to - (from + 4));

	if (!m->full)
		memcpy(from, &by, 4);
}

static inline void
land(OUT *m, uint8_t *from)
{
	aim(m, from, m->p);
}

static inline void
call_c(OUT *m, const void *f)
{
	put_ptr(m, AX, f);
	rr(m, 0xff, 2, AX);
}

#endif
