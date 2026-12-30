/* SPDX-License-Identifier: 0BSD */
/* Which addresses are only there for ads, or to follow people around. The list
 * was put together for this browser, and nothing in it is from others' lists. */
#ifndef ADS_H
#define ADS_H

#include "base.h"

/* What a page of that address wants from another one. Never the site's own. */
bool ads_known(const char *page, const char *url);
/* Is this host in a list of them? "a.com" also stands for "b.a.com". */
bool ads_host_in(const char *host, const char *list);
/* The boxes that ads leave behind, as a style sheet */
extern const char ads_css[];

#endif
