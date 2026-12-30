/* SPDX-License-Identifier: 0BSD */
/* The browser's own pages: about:start and the others */
#ifndef OWN_H
#define OWN_H

/* The HTML of about:something, or NULL if there's no such page. Some of them do
 * something; the address is the one to show afterwards. The caller frees
 * both. */
char *own_page(const char *url, char **shown);
/* Something was forgotten: open pages have to hear of it. The host's owner, or
 * NULL for all. */
extern void (*own_forgot)(const char *host);
/* And of the history */
extern void (*own_forgot_past)(void);

#endif
