/* SPDX-License-Identifier: 0BSD */
#include "shape.h"
#include "picture.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { POINTS_MOST = 400000, ROWS = 5 };	/* rows of samples in a pixel */

static void
point(struct shape *s, float x, float y, bool up)
{
	if (s->n >= POINTS_MOST || !isfinite(x) || !isfinite(y))
		return;
	if (s->n == s->room) {
		s->room = s->room > 0 ? s->room * 2 : 32;
		s->p = xrealloc(s->p, sizeof(*s->p) * (size_t)s->room);
	}
	s->p[s->n++] = (struct corner){ x, y, up || s->n == 0 };
	s->x = x;
	s->y = y;
}

void
shape_move(struct shape *s, float x, float y)
{
	point(s, x, y, true);
	s->sx = x;
	s->sy = y;
}

void
shape_line(struct shape *s, float x, float y)
{
	point(s, x, y, false);
}

void
shape_cubic(struct shape *s, float x1, float y1, float x2, float y2, float x,
    float y)
{
	float x0 = s->x, y0 = s->y;
	int i, n = 16;

	for (i = 1; i <= n; i++) {
		float t = (float)i / (float)n, u = 1 - t;

		point(s, u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t *
		    x2 + t * t * t * x, u * u * u * y0 + 3 * u * u * t * y1 +
		    3 * u * t * t * y2 + t * t * t * y, false);
	}
}

void
shape_quad(struct shape *s, float x1, float y1, float x, float y)
{
	shape_cubic(s, s->x + (x1 - s->x) * 2 / 3, s->y + (y1 - s->y) * 2 / 3,
	    x + (x1 - x) * 2 / 3, y + (y1 - y) * 2 / 3, x, y);
}

/* From the notes on arcs in the SVG specification */
void
shape_arc(struct shape *s, float rx, float ry, float turn, bool large,
    bool sweep, float x, float y)
{
	float x0 = s->x, y0 = s->y, c = cosf(turn * (float)M_PI / 180), n =
	    sinf(turn * (float)M_PI / 180), dx = (x0 - x) / 2, dy = (y0 - y) /
	    2, a, b, k, cx, cy, mx, my, from, by;
	int i, steps;

	rx = fabsf(rx);
	ry = fabsf(ry);
	if (rx == 0 || ry == 0 || (dx == 0 && dy == 0)) {
		shape_line(s, x, y);
		return;
	}
	a = c * dx + n * dy;
	b = -n * dx + c * dy;
	k = a * a / (rx * rx) + b * b / (ry * ry);
	if (k > 1) {
		rx *= sqrtf(k);
		ry *= sqrtf(k);
	}
	k = (rx * rx * ry * ry - rx * rx * b * b - ry * ry * a * a) /
	    (rx * rx * b * b + ry * ry * a * a);
	k = sqrtf(fmaxf(k, 0)) * (large == sweep ? -1 : 1);
	cx = k * rx * b / ry;
	cy = -k * ry * a / rx;
	mx = c * cx - n * cy + (x0 + x) / 2;
	my = n * cx + c * cy + (y0 + y) / 2;
	from = atan2f((b - cy) / ry, (a - cx) / rx);
	by = atan2f((-b - cy) / ry, (-a - cx) / rx) - from;
	if (sweep && by < 0)
		by += 2 * (float)M_PI;
	else if (!sweep && by > 0)
		by -= 2 * (float)M_PI;
	steps = 2 + (int)(fabsf(by) * 10);
	for (i = 1; i < steps; i++) {
		float t = from + by * (float)i / (float)steps, u = rx *
		    cosf(t), v = ry * sinf(t);

		point(s, c * u - n * v + mx, n * u + c * v + my, false);
	}
	point(s, x, y, false);
}

void
shape_close(struct shape *s)
{
	if (s->n == 0)
		return;
	if (s->x != s->sx || s->y != s->sy)
		point(s, s->sx, s->sy, false);
	/* What comes next without a move begins there. */
	s->x = s->sx;
	s->y = s->sy;
}

void
shape_free(struct shape *s)
{
	free(s->p);
	memset(s, 0, sizeof(*s));
}

static bool
number(const char **p, const char *end, float *v, bool flag)
{
	const char *s = *p;
	char text[40], *stop;
	int n = 0;
	bool dot = false, exp = false;

	while (s < end && (is_space(*s) || *s == ','))
		s++;
	if (flag) {
		if (s == end || (*s != '0' && *s != '1'))
			return false;
		*v = *s == '1';
		*p = s + 1;
		return true;
	}
	while (s < end && n < 39) {
		if (is_digit(*s))
			;
		else if (*s == '.' && !dot && !exp)
			dot = true;
		else if ((*s == '-' || *s == '+') && (n == 0 ||
		    lower(text[n - 1]) == 'e'))
			;
		else if (lower(*s) == 'e' && !exp && n > 0)
			exp = true;
		else
			break;
		text[n++] = *s++;
	}
	text[n] = '\0';
	*v = strtof(text, &stop);
	if (stop == text || !isfinite(*v))
		return false;
	*p = s;
	return true;
}

void
shape_path(struct shape *s, const char *d, size_t n)
{
	const char *p = d, *end = d + n;
	float v[7], cx = 0, cy = 0;	/* the last curve's handle */
	char c = 0, was = 0;
	bool closed = false;

	while (p < end) {
		static const char kinds[] = "mlhvcsqtaz";
		static const int needs[] = { 2, 2, 1, 1, 6, 4, 4, 2, 7, 0 };
		const char *k;
		int i, need;
		float x, y;
		bool by;

		while (p < end && (is_space(*p) || *p == ','))
			p++;
		if (p == end)
			break;
		if (is_alpha(*p))
			c = *p++;
		else if (c == 0 || lower(c) == 'z')
			return;
		k = strchr(kinds, lower(c));
		if (k == NULL || c == 0)
			return;
		need = needs[k - kinds];
		by = c >= 'a';
		for (i = 0; i < need; i++)
			if (!number(&p, end, &v[i], *k == 'a' && (i == 3 || i ==
			    4)))
				return;
		x = by ? s->x : 0;
		y = by ? s->y : 0;
		if (closed && *k != 'm' && *k != 'z')
			shape_move(s, s->x, s->y);
		closed = false;
		switch (*k) {
		case 'm':
			shape_move(s, x + v[0], y + v[1]);
			c = by ? 'l' : 'L';
			break;
		case 'l':
			shape_line(s, x + v[0], y + v[1]);
			break;
		case 'h':
			shape_line(s, x + v[0], s->y);
			break;
		case 'v':
			shape_line(s, s->x, y + v[0]);
			break;
		case 'c':
			cx = x + v[2];
			cy = y + v[3];
			shape_cubic(s, x + v[0], y + v[1], cx, cy, x + v[4], y +
			    v[5]);
			break;
		case 's': {
			float ax = s->x, ay = s->y;

			if (was == 'c' || was == 's') {
				ax = 2 * s->x - cx;
				ay = 2 * s->y - cy;
			}
			cx = x + v[0];
			cy = y + v[1];
			shape_cubic(s, ax, ay, cx, cy, x + v[2], y + v[3]);
			break;
		}
		case 'q':
			cx = x + v[0];
			cy = y + v[1];
			shape_quad(s, cx, cy, x + v[2], y + v[3]);
			break;
		case 't':
			if (was == 'q' || was == 't') {
				cx = 2 * s->x - cx;
				cy = 2 * s->y - cy;
			} else {
				cx = s->x;
				cy = s->y;
			}
			shape_quad(s, cx, cy, x + v[0], y + v[1]);
			break;
		case 'a':
			shape_arc(s, v[0], v[1], v[2], v[3] != 0, v[4] != 0, x +
			    v[5], y + v[6]);
			break;
		case 'z':
			shape_close(s);
			closed = true;
			break;
		}
		was = *k;
	}
}

void
shape_turn(struct shape *s, const float *m)
{
	int i;

	for (i = 0; i < s->n; i++) {
		float x = s->p[i].x, y = s->p[i].y;

		s->p[i].x = m[0] * x + m[2] * y + m[4];
		s->p[i].y = m[1] * x + m[3] * y + m[5];
	}
}

/* Parts of a line overlap; they all have to go around the same way. */
static void
part(struct shape *out, const struct corner *c, int n)
{
	float area = 0;
	int i;

	for (i = 0; i < n; i++) {
		const struct corner *a = &c[i], *b = &c[(i + 1) % n];

		area += a->x * b->y - b->x * a->y;
	}
	for (i = 0; i < n; i++) {
		const struct corner *a = &c[area < 0 ? n - 1 - i : i];

		point(out, a->x, a->y, i == 0);
	}
}

static void
dot(struct shape *out, float x, float y, float r)
{
	struct corner c[24];
	int i;

	for (i = 0; i < 24; i++) {
		float a = (float)i * (float)M_PI / 12;

		c[i].x = x + r * cosf(a);
		c[i].y = y + r * sinf(a);
	}
	part(out, c, 24);
}

float
shape_length(const struct shape *s)
{
	float all = 0;
	int i;

	for (i = 1; i < s->n; i++)
		if (!s->p[i].up)
			all += hypotf(s->p[i].x - s->p[i - 1].x, s->p[i].y -
			    s->p[i - 1].y);
	return all;
}

void
shape_dash(const struct shape *s, const float *dash, int n, float at,
    struct shape *out)
{
	float all = 0, left;
	int i, k, first;
	bool on;

	for (i = 0; i < n; i++)
		all += dash[i];
	/* With an odd number of them, gaps and lines change places. */
	at = fmodf(at, all * (float)(1 + n % 2));
	at += at < 0 ? all * (float)(1 + n % 2) : 0;
	for (first = 0; at >= dash[first % n] && at > 0; first++)
		at -= dash[first % n];
	k = first;
	left = dash[k % n] - at;
	on = k % 2 == 0;
	for (i = 0; i < s->n; i++) {
		const struct corner *b = &s->p[i], *a = b - 1;
		float len, done = 0;

		if (b->up) {
			k = first;
			left = dash[k % n] - at;
			on = k % 2 == 0;
			if (on)
				shape_move(out, b->x, b->y);
			continue;
		}
		len = hypotf(b->x - a->x, b->y - a->y);
		while (len - done > left && out->n < 200000) {
			float t = (done += left) / len, x = a->x + (b->x - a->x)
			    * t, y = a->y + (b->y - a->y) * t;

			if (on)
				shape_line(out, x, y);
			else
				shape_move(out, x, y);
			on = !on;
			left = dash[++k % n];
		}
		left -= len - done;
		if (on)
			shape_line(out, b->x, b->y);
	}
}

void
shape_stroke(const struct shape *s, struct shape *out, float width,
    bool round_caps, bool square_caps, bool round_joins)
{
	float r = width / 2;
	int i, from = 0, end = -1;

	for (i = 0; i < s->n; i++) {
		const struct corner *a, *b = &s->p[i], *next = NULL;
		struct corner c[4];
		float dx, dy, len, ex, ey;
		bool last, first, closed;

		if (b->up) {
			from = i;
			if (i + 1 == s->n || s->p[i + 1].up) {
				if (round_caps)
					dot(out, b->x, b->y, r);
			}
			continue;
		}
		a = b - 1;
		dx = b->x - a->x;
		dy = b->y - a->y;
		len = sqrtf(dx * dx + dy * dy);
		for (end = end < i ? i : end; end + 1 < s->n && !s->p[end +
		    1].up; end++)
			;
		closed = s->p[from].x == s->p[end].x && s->p[from].y ==
		    s->p[end].y;
		last = i == end;
		first = i == from + 1;
		if (!last)
			next = b + 1;
		else if (closed)
			next = &s->p[from + 1];
		if (len == 0)
			continue;
		dx *= r / len;
		dy *= r / len;
		ex = first && !closed && square_caps ? dx : 0;
		ey = first && !closed && square_caps ? dy : 0;
		c[0] = (struct corner){ a->x - ex - dy, a->y - ey + dx, 0 };
		c[1] = (struct corner){ a->x - ex + dy, a->y - ey - dx, 0 };
		ex = last && !closed && square_caps ? dx : 0;
		ey = last && !closed && square_caps ? dy : 0;
		c[2] = (struct corner){ b->x + ex + dy, b->y + ey - dx, 0 };
		c[3] = (struct corner){ b->x + ex - dy, b->y + ey + dx, 0 };
		part(out, c, 4);
		if (round_caps && !closed && first)
			dot(out, a->x, a->y, r);
		if (round_caps && !closed && last)
			dot(out, b->x, b->y, r);
		if (next != NULL) {
			float nx = next->x - b->x, ny = next->y - b->y, l =
			    sqrtf(nx * nx + ny * ny), side, t;

			if (l == 0)
				continue;
			nx *= r / l;
			ny *= r / l;
			side = dx * ny - dy * nx > 0 ? 1 : -1;
			if (round_joins && fabsf(dx * ny - dy * nx) > 0.02f *
			    r * r) {
				dot(out, b->x, b->y, r);
				continue;
			}
			/* A point, if it isn't too long */
			c[0] = (struct corner){ b->x, b->y, 0 };
			c[1] = (struct corner){ b->x + side * dy, b->y - side *
			    dx, 0 };
			c[2] = (struct corner){ b->x + side * ny, b->y - side *
			    nx, 0 };
			t = r * r + dx * nx + dy * ny;
			if (t > r * r * 0.13f) {
				float mx = side * (dy + ny) * r * r / t, my =
				    -side * (dx + nx) * r * r / t;

				c[3] = c[2];
				c[2] = (struct corner){ b->x + mx, b->y + my,
				    0 };
				part(out, c, 4);
			} else
				part(out, c, 3);
		}
	}
}

struct crossing {
	float x;
	int way, edge;
};

static int
by_x(const void *a, const void *b)
{
	const struct crossing *p = a, *q = b;

	return p->x < q->x ? -1 : p->x > q->x;
}

struct edge {
	float x0, y0, y1, lean;	/* lean: how far right for each down */
	int way, row;		/* the first row of samples that it's in */
};

/* How far down a row of samples is */
static float
sample_y(int row)
{
	return ((float)row + 0.5f) * (1.0f / ROWS);
}

/* In the order they begin in, going down from pixel y0: they're counted. */
static struct edge *
edges_sort(struct edge *e, int n, int y0, int y1)
{
	int first = y0 * ROWS, rows = (y1 - y0) * ROWS, i, k, sum = 0;
	struct edge *out = xmalloc(sizeof(*out) * (size_t)n);
	int *count = xcalloc((size_t)rows + 1, sizeof(*count));

	for (i = 0; i < n; i++) {
		if (!(e[i].y0 < (float)y1))
			k = rows;
		else {
			k = e[i].y0 <= (float)y0 ? first : (int)(e[i].y0 *
			    ROWS);
			while (k > first && sample_y(k - 1) >= e[i].y0)
				k--;
			while (sample_y(k) < e[i].y0)
				k++;
			k = k - first < rows ? k - first : rows;
		}
		e[i].row = k;
		count[k]++;
	}
	for (i = 0; i <= rows; i++) {
		k = count[i];
		count[i] = sum;
		sum += k;
	}
	for (i = 0; i < n; i++)
		out[count[e[i].row]++] = e[i];
	free(count);
	free(e);
	return out;
}

static uint32_t
fill_at(const struct fill *f, float x, float y)
{
	float t = f->ax * x + f->ay * y + f->a0;

	if (f->radial) {
		float u = f->bx * x + f->by * y + f->b0;

		t = sqrtf(t * t + u * u);
	}
	return f->steps[!(t > 0) ? 0 : t >= 1 ? 255 : (int)(t * 255)];
}

void
shape_fill(struct image *im, const struct shape *s, bool evenodd,
    const struct fill *f, float opacity)
{
	struct edge *e = xmalloc(sizeof(*e) * (size_t)(2 * s->n + 1));
	struct crossing *c;
	float *cover, top = 1e9f, bottom = -1e9f, left = 1e9f, right = -1e9f;
	int *active, n = 0, i, from = 0, y, y0, y1, nactive = 0, next = 0, x0, x1;
	uint32_t color = premultiply(f->color);

	for (i = 0; i <= s->n; i++) {
		struct corner a, b;
		float lean;

		if (i == s->n || s->p[i].up) {
			/* Back to where this part began */
			if (i > 0) {
				a = s->p[i - 1];
				b = s->p[from];
			}
			from = i;
			if (i == 0)
				continue;
		} else {
			a = s->p[i - 1];
			b = s->p[i];
		}
		if (a.y == b.y)
			continue;
		lean = (b.x - a.x) / (b.y - a.y);
		e[n] = a.y < b.y ? (struct edge){ a.x, a.y, b.y, lean, 1, 0 } :
		    (struct edge){ b.x, b.y, a.y, lean, -1, 0 };
		top = e[n].y0 < top ? e[n].y0 : top;
		bottom = e[n].y1 > bottom ? e[n].y1 : bottom;
		left = a.x < left ? a.x : left;
		left = b.x < left ? b.x : left;
		right = a.x > right ? a.x : right;
		right = b.x > right ? b.x : right;
		n++;
	}
	if (n == 0 || bottom <= 0 || top >= (float)im->h || im->w <= 0 || right
	    <= 0 || left >= (float)im->w) {
		free(e);
		return;
	}
	y0 = top > 0 ? (int)top : 0;
	y1 = bottom < (float)im->h ? (int)ceilf(bottom) : im->h;
	/* What it can cover, and one more for what's between two pixels */
	x0 = left > 0 ? (int)left : 0;
	x1 = right < (float)im->w ? (int)ceilf(right) : im->w;
	x0 = x0 > 0 ? x0 - 1 : 0;
	x1 = x1 < im->w ? x1 + 1 : im->w;
	e = edges_sort(e, n, y0, y1);
	c = xmalloc(sizeof(*c) * (size_t)n);
	active = xmalloc(sizeof(*active) * (size_t)n);
	cover = xcalloc((size_t)(x1 - x0 + 2), sizeof(*cover));
	for (y = y0; y < y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		int r, x, lo = x1 - x0, hi = 0;

		for (r = 0; r < ROWS; r++) {
			float sy = sample_y(y * ROWS + r);
			int k = 0, m, wind = 0, moves = 0;

			while (next < n && e[next].row <= (y - y0) * ROWS + r)
				active[nactive++] = next++;
			for (i = 0; i < nactive; i++) {
				const struct edge *q = &e[active[i]];

				if (q->y1 <= sy)
					continue;
				c[k].edge = active[i];
				c[k].x = q->x0 + q->lean * (sy - q->y0);
				c[k++].way = q->way;
			}
			/* They're nearly in the order of the row before, so
			 * there's little to move. */
			for (i = 1; i < k && moves <= 16 * k; i++) {
				struct crossing q = c[i];

				for (m = i; m > 0 && c[m - 1].x > q.x; m--)
					c[m] = c[m - 1];
				c[m] = q;
				moves += i - m;
			}
			if (i < k)
				qsort(c, (size_t)k, sizeof(*c), by_x);
			nactive = k;
			for (i = 0; i < k; i++)
				active[i] = c[i].edge;
			for (i = 0; i + 1 < k; i++) {
				float a, b;
				int ia, ib;

				wind += c[i].way;
				if (evenodd ? (i & 1) != 0 : wind == 0)
					continue;
				a = c[i].x;
				b = c[i + 1].x;
				a = a > (float)x0 ? a : (float)x0;
				b = b < (float)x1 ? b : (float)x1;
				if (b <= a)
					continue;
				/* Steps up at a and down at b, added up below */
				ia = (int)a - x0;
				ib = (int)b - x0;
				a -= (float)x0;
				b -= (float)x0;
				cover[ia] += 1 - (a - (float)ia);
				cover[ia + 1] += a - (float)ia;
				cover[ib] -= 1 - (b - (float)ib);
				cover[ib + 1] -= b - (float)ib;
				lo = ia < lo ? ia : lo;
				hi = ib + 1 > hi ? ib + 1 : hi;
			}
		}
		if (hi > x1 - x0)
			hi = x1 - x0;
		row += x0;
		{
			float sum = 0;

			for (x = lo; x < hi; x++) {
				int v, more = 1;

				sum += cover[x];
				v = (int)(sum * 255 * opacity / ROWS + 0.5f);
				/* Much of it changes nothing: four at once */
				while (x + more + 4 <= hi) {
					uint64_t four[2];

					memcpy(four, &cover[x + more],
					    sizeof(four));
					if ((four[0] | four[1]) != 0)
						break;
					more += 4;
				}
				while (x + more < hi && cover[x + more] == 0)
					more++;
				if (v > 0 && more > 1 && (f->steps == NULL ||
				    f->ax == 0)) {
					over_row(row + x, f->steps != NULL ?
					    fill_at(f, (float)(x + x0) + 0.5f,
					    (float)y + 0.5f) : color, v > 255 ? 255 :
					    (unsigned)v, more);
					v = 0;
				}
				if (v <= 0) {
					x += more - 1;
					continue;
				}
				row[x] = over(row[x], f->steps != NULL ?
				    fill_at(f, (float)(x + x0) + 0.5f, (float)y
				    + 0.5f) : color, v > 255 ? 255 :
				    (unsigned)v);
			}
		}
		if (lo < x1 - x0)
			memset(cover + lo, 0, sizeof(*cover) * (size_t)(x1 - x0
			    + 2 - lo));
	}
	free(cover);
	free(active);
	free(c);
	free(e);
}
