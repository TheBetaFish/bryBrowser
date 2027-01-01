/* SPDX-License-Identifier: 0BSD */
/* HTTP/3: like HTTP/2, but over QUIC (RFC 9114), each request a lane as in
 * lane.h. A server says itself that it can do that (RFC 7838). Until there's a
 * connection, and whenever there can't be one, it's done as before. */
#ifndef H3_H
#define H3_H

#include "lane.h"

/* A server said this in the header Alt-Svc of its answer. */
void h3_heard(const char *key, const struct url *u, const char *value);
/* One more request to this server, or NULL if there's no connection to it.
 * If there could be one, somebody is sent to make it, and that's waited for up
 * to ms. */
struct conn *h3_more(const char *key, struct request *r, int ms);
/* Forget what servers said: of this host, or of all if it's NULL */
void h3_forget(const char *host);

#endif
