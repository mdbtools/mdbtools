/* MDB Tools - A library for reading MS Access database file
 * Copyright (C) 2000 Brian Bruns
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <stdio.h>
#include <string.h>
#include "mdbtools.h"

/* Length in bytes of the UTF-8 character at @p, or 1 if @p does not
 * start a valid UTF-8 sequence (so non-UTF-8 bytes keep matching
 * byte-wise, as before). */
static int mdb_utf8_char_len(const char *p)
{
	unsigned char c = (unsigned char)*p;
	int len, i;

	if (c < 0x80)
		return 1;
	if ((c & 0xE0) == 0xC0)
		len = 2;
	else if ((c & 0xF0) == 0xE0)
		len = 3;
	else if ((c & 0xF8) == 0xF0)
		len = 4;
	else
		return 1;
	for (i = 1; i < len; i++) {
		if (((unsigned char)p[i] & 0xC0) != 0x80)
			return 1;
	}
	return len;
}

/**
 *
 * @param s: String to search within.
 * @param r: Search pattern.
 *
 * Tests the string @s to see if it matches the search pattern @r.  In the
 * search pattern, a percent sign indicates matching on any number of
 * characters, and an underscore indicates matching any single character.
 *
 * @Returns: 1 if the string matches, 0 if the string does not match.
 */
int mdb_like_cmp(char *s, char *r)
{
	char *star_r = NULL;	/* pattern just after the last '%' */
	char *star_s = NULL;	/* string position that '%' has consumed up to */

	mdb_debug(MDB_DEBUG_LIKE, "comparing %s and %s", s, r);

	/* Iterative wildcard match.  The previous implementation recursed
	 * once for every position a '%' could consume, so a pattern with
	 * several '%' wildcards against a long non-matching string took
	 * exponential time (and recomputed strlen() at every step).
	 * Remembering only the most recent '%' and letting it consume one
	 * more character on each mismatch is sufficient: any match can be
	 * rewritten so that earlier '%' wildcards consume as little as
	 * possible, which the greedy scan already achieves.  This bounds
	 * the work by O(strlen(s) * strlen(r)) with no recursion. */
	while (*s) {
		if (*r == '_') {
			/* '_' matches one character, not one byte. */
			s += mdb_utf8_char_len(s);
			r++;
		} else if (*r == '%') {
			star_r = ++r;
			star_s = s;
		} else if (*r == *s) {
			s++;
			r++;
		} else if (star_r) {
			/* Let the last '%' consume one more character. */
			r = star_r;
			star_s += mdb_utf8_char_len(star_s);
			s = star_s;
		} else {
			return 0;
		}
	}
	while (*r == '%')
		r++;
	return (*r == '\0');
}

/**
 *
 * @param s: String to search within.
 * @param r: Case-insensitive search pattern.
 *
 * Tests the string @s to see if it matches the search pattern @r without
 * regard to case; this mimics the behavior of the Access LIKE operator. In the
 * search pattern, a percent sign indicates matching on any number of
 * characters, and an underscore indicates matching any single character.
 *
 * @Returns: 1 if the string matches, 0 if the string does not match.
 */
int mdb_ilike_cmp(char *s, char *r) {
	char *s1 = g_utf8_casefold(s, -1);
	char *r1 = g_utf8_casefold(r, -1);
	int result = mdb_like_cmp(s1, r1);
	g_free(s1);
	g_free(r1);
	return result;
}

