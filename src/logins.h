/* SPDX-License-Identifier: 0BSD */
/* Names and passwords for sites. They're in a file of their own, that only the
 * user can read. With a password for all of them, it's encrypted, too. Pages
 * get none of this but what the user picks for them. */
#ifndef LOGINS_H
#define LOGINS_H

#include "base.h"

struct login {
	char *origin, *name, *word;
	int64_t used;
};
extern struct login *logins;		/* in the order of origins, names */
extern int nlogins;
extern unsigned logins_turn;		/* another number when one changed */

void logins_load(void);
bool logins_guarded(void);		/* there's a password for them */
bool logins_shut(void);			/* and nobody has said it yet */
bool logins_open(const char *master);	/* false: it's not that one */
void logins_close(void);
/* With NULL, there's none any more. False and errno if it can't be written;
 * so do the next two. */
bool logins_guard(const char *master);
bool login_keep(const char *origin, const char *name, const char *word);
bool login_drop(int i);
int login_find(const char *origin, const char *name);	/* or -1 */
/* The one of this origin that was used last, but for those in not */
int login_next(const char *origin, const bool *not);
void login_used(int i);
bool logins_forget(void);		/* all of them */

/* Whose passwords this page may have, or NULL: it has to have come in a way
 * that nobody could change. The caller frees it. */
char *login_origin(const char *url);

#endif
