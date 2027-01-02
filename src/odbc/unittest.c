/* FreeTDS - Library of routines accessing Sybase and Microsoft databases
 * Copyright (C) 1998-1999  Brian Bruns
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
#include <sql.h>
#include <sqlext.h>
#include "mdbtools.h"

// This test requires the presence of nwind.mdb in the MDBPATH.
// It is stored in a separate repository: https://github.com/mdbtools/mdbtestdata

#define SALES_PERSON_LEN 2
#define STATUS_LEN 6

SQLSMALLINT       sOrderID;
SQLSMALLINT       sCustID;
DATE_STRUCT dsOpenDate;
SQLCHAR       szSalesPerson[SALES_PERSON_LEN] = "D";
SQLCHAR       szStatus[STATUS_LEN];
SQLINTEGER      cbOrderID = 0, cbCustID = 0, cbOpenDate = 0, cbSalesPerson = SQL_NTS,
            cbStatus = SQL_NTS;
SQLRETURN   retcode;
HENV        henv;
HDBC        hdbc;
SQLHSTMT    hstmt;

#ifdef HAVE_ICONV
static int set_charset(const char *value)
{
#ifdef _WIN32
	return _putenv_s("MDBICONV", value ? value : "");
#else
	return value ? setenv("MDBICONV", value, 1) : unsetenv("MDBICONV");
#endif
}
#endif

static int test_unicode_conversion(void)
{
#ifdef HAVE_ICONV
	static const struct {
		const char *name, *charset, *stored, *text;
		size_t stored_len;
		int write;
	} cases[] = {
		{ "ASCII", "UTF-8", "a\0b\0", "ab", 4, 1 },
		{ "BMP", "UTF-8", "\xe5\x65\xe9\0", "\xe6\x97\xa5\xc3\xa9", 4, 1 },
		/* Yoshida: U+20BB7 followed by U+7530. */
		{ "Japanese surname", "UTF-8", "\x42\xd8\xb7\xdf\x30\x75",
			"\xf0\xa0\xae\xb7\xe7\x94\xb0", 6, 1 },
		/* U+10000, U+1F680, and U+10FFFF use surrogate pairs. */
		{ "U+10000", "UTF-8", "\0\xd8\0\xdc", "\xf0\x90\x80\x80", 4, 1 },
		{ "U+1F680", "UTF-8", "\x3d\xd8\x80\xde", "\xf0\x9f\x9a\x80", 4, 1 },
		{ "U+10FFFF", "UTF-8", "\xff\xdb\xff\xdf", "\xf4\x8f\xbf\xbf", 4, 1 },
		/* Compression switches to UTF-16LE for the surrogate pair. */
		{ "compressed", "UTF-8", "\xff\xfe" "abcdef\0\x3d\xd8\x80\xde\0z",
			"abcdef\xf0\x9f\x9a\x80z", 15, 1 },
		{ "isolated high surrogate", "UTF-8", "\0\xd8", "?", 2, 0 },
		{ "isolated low surrogate", "UTF-8", "\0\xdc", "?", 2, 0 },
		{ "high surrogate before ASCII", "UTF-8", "\0\xd8" "a\0", "?a", 4, 0 },
		{ "target charset", "ISO-8859-1", "\xe9\0", "\xe9", 2, 1 }
	};
	MdbFile file = { 0 };
	MdbHandle mdb = { 0 };
	const char *charset = getenv("MDBICONV");
	char *saved_charset = charset ? strdup(charset) : NULL;
	char text[64], stored[64];
	size_t i;
	int len, failed = 0;

	file.jet_version = MDB_VER_JET4;
	mdb.f = &file;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (set_charset(cases[i].charset)) {
			failed = 1;
			break;
		}
		mdb_iconv_init(&mdb);
		if (mdb.iconv_in == (iconv_t)-1 || mdb.iconv_out == (iconv_t)-1) {
			fprintf(stderr, "%s: cannot open text converter\n", cases[i].name);
			failed = 1;
		} else {
			len = mdb_unicode2ascii(&mdb, cases[i].stored, cases[i].stored_len, text, sizeof(text));
			if (len != (int)strlen(cases[i].text) || strcmp(text, cases[i].text) != 0) {
				fprintf(stderr, "%s: text conversion failed\n", cases[i].name);
				failed = 1;
			}
			if (cases[i].write) {
				len = mdb_ascii2unicode(&mdb, cases[i].text, 0, stored, sizeof(stored));
				if (len != (int)cases[i].stored_len || memcmp(stored, cases[i].stored, cases[i].stored_len) != 0) {
					fprintf(stderr, "%s: reverse text conversion failed\n", cases[i].name);
					failed = 1;
				}
			}
		}
		mdb_iconv_close(&mdb);
	}
	if (saved_charset) {
		set_charset(saved_charset);
		free(saved_charset);
	} else {
		set_charset(NULL);
	}
	if (failed)
		return 1;
	printf("UTF-16 text conversion test passed.\n");
#else
	printf("Skipping UTF-16 text conversion test (iconv disabled).\n");
#endif
	return 0;
}

static void printStatementError(HSTMT hstmt, char *msg)
{
	UCHAR  szSqlState[6];
	UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
	SQLINTEGER dwNativeError;
	SWORD  wErrorMsg;

	SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

	fprintf(stderr,"%s\n%s\n%s\n",msg,
		szSqlState, szErrorMsg);
}


static int expect_state(HSTMT hstmt, SQLRETURN ret, SQLRETURN expected_ret,
		const char *expected_state, const char *what)
{
	SQLCHAR state[6] = "";
	SQLCHAR msg[SQL_MAX_MESSAGE_LENGTH] = "";
	SQLINTEGER native;
	SQLSMALLINT len;

	if (ret != expected_ret) {
		fprintf(stderr, "%s: returned %d, expected %d\n", what, ret, expected_ret);
		return 1;
	}
	if (!expected_state)
		return 0;
	SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, state, &native, msg, sizeof(msg), &len);
	if (strcmp((char *)state, expected_state) != 0) {
		fprintf(stderr, "%s: SQLSTATE %s, expected %s\n", what, state, expected_state);
		return 1;
	}
	printf("%s: %s %s\n", what, state, msg);
	return 0;
}

/* Statement attributes (issue #434): Qt asks for a static cursor; the
 * driver substitutes a forward-only one and says so with 01S02. */
static int test_stmt_attrs(HDBC hdbc, HSTMT hstmt)
{
	SQLUSMALLINT exists = SQL_FALSE;
	SQLULEN value;
	SQLINTEGER len;
	int i;

	printf("\nTesting statement attributes (issue #434)...\n");
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND); /* earlier bindings have gone out of scope */

	SQLGetFunctions(hdbc, SQL_API_SQLSETSTMTATTR, &exists);
	if (exists != SQL_TRUE) {
		fprintf(stderr, "SQLGetFunctions does not report SQLSetStmtAttr\n");
		return 1;
	}

	if (expect_state(hstmt, SQLSetStmtAttr(hstmt, SQL_ATTR_CURSOR_TYPE,
				(SQLPOINTER)SQL_CURSOR_STATIC, SQL_IS_UINTEGER),
				SQL_SUCCESS_WITH_INFO, "01S02", "SQL_ATTR_CURSOR_TYPE=SQL_CURSOR_STATIC"))
		return 1;
	value = SQL_CURSOR_STATIC;
	if (expect_state(hstmt, SQLGetStmtAttr(hstmt, SQL_ATTR_CURSOR_TYPE, &value, 0, &len),
				SQL_SUCCESS, NULL, "get SQL_ATTR_CURSOR_TYPE"))
		return 1;
	if (value != SQL_CURSOR_FORWARD_ONLY) {
		fprintf(stderr, "SQL_ATTR_CURSOR_TYPE is %lu, expected forward-only\n", (unsigned long)value);
		return 1;
	}
	value = SQL_SCROLLABLE;
	SQLGetStmtAttr(hstmt, SQL_ATTR_CURSOR_SCROLLABLE, &value, 0, &len);
	if (value != SQL_NONSCROLLABLE) {
		fprintf(stderr, "SQL_ATTR_CURSOR_SCROLLABLE is %lu, expected nonscrollable\n", (unsigned long)value);
		return 1;
	}
	if (expect_state(hstmt, SQLSetStmtAttr(hstmt, SQL_ATTR_CURSOR_TYPE,
				(SQLPOINTER)SQL_CURSOR_FORWARD_ONLY, SQL_IS_UINTEGER),
				SQL_SUCCESS, NULL, "SQL_ATTR_CURSOR_TYPE=SQL_CURSOR_FORWARD_ONLY"))
		return 1;
	if (expect_state(hstmt, SQLSetStmtAttr(hstmt, SQL_ATTR_CONCURRENCY,
				(SQLPOINTER)SQL_CONCUR_READ_ONLY, SQL_IS_UINTEGER),
				SQL_SUCCESS, NULL, "SQL_ATTR_CONCURRENCY=SQL_CONCUR_READ_ONLY"))
		return 1;
	if (expect_state(hstmt, SQLSetStmtAttr(hstmt, SQL_ATTR_ROW_ARRAY_SIZE,
				(SQLPOINTER)10, SQL_IS_UINTEGER),
				SQL_SUCCESS_WITH_INFO, "01S02", "SQL_ATTR_ROW_ARRAY_SIZE=10"))
		return 1;
	if (expect_state(hstmt, SQLSetStmtOption(hstmt, SQL_CONCURRENCY, SQL_CONCUR_LOCK),
				SQL_SUCCESS_WITH_INFO, "01S02", "SQLSetStmtOption(SQL_CONCURRENCY)"))
		return 1;
	if (expect_state(hstmt, SQLSetStmtAttr(hstmt, SQL_ATTR_ROWS_FETCHED_PTR,
				&value, SQL_IS_POINTER),
				SQL_ERROR, "HYC00", "SQL_ATTR_ROWS_FETCHED_PTR"))
		return 1;

	/* The statement must still work after all that */
	if (expect_state(hstmt, SQLExecDirect(hstmt, (SQLCHAR *)"select * from Shippers", SQL_NTS),
				SQL_SUCCESS, NULL, "SQLExecDirect"))
		return 1;
	for (i = 0; SQLFetch(hstmt) == SQL_SUCCESS; i++)
		;
	if (i != 3) {
		fprintf(stderr, "Fetched %d rows from Shippers, expected 3\n", i);
		return 1;
	}
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Statement attribute test passed.\n");
	return 0;
}

/* SQLPrimaryKeys (issue #431) */
static int check_primary_keys(HSTMT hstmt, const char *table, int nkeys, const char **keys)
{
	SQLCHAR table_name[128], column_name[128], pk_name[128];
	SQLSMALLINT key_seq, ncols = 0;
	SQLLEN len;
	int i;

	retcode = SQLPrimaryKeys(hstmt, NULL, 0, NULL, 0, (SQLCHAR *)table, SQL_NTS);
	if (retcode != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLPrimaryKeys");
		return 1;
	}
	SQLNumResultCols(hstmt, &ncols);
	if (ncols != 6) {
		fprintf(stderr, "SQLPrimaryKeys returned %d columns, expected 6\n", ncols);
		return 1;
	}
	for (i = 0; (retcode = SQLFetch(hstmt)) == SQL_SUCCESS; i++) {
		SQLGetData(hstmt, 3, SQL_C_CHAR, table_name, sizeof(table_name), &len);
		SQLGetData(hstmt, 4, SQL_C_CHAR, column_name, sizeof(column_name), &len);
		SQLGetData(hstmt, 5, SQL_C_SSHORT, &key_seq, sizeof(key_seq), &len);
		SQLGetData(hstmt, 6, SQL_C_CHAR, pk_name, sizeof(pk_name), &len);
		printf("  %s.%s KEY_SEQ=%d PK_NAME=%s\n", table_name, column_name, key_seq, pk_name);
		if (i >= nkeys || strcmp((char *)column_name, keys[i]) != 0 || key_seq != i + 1) {
			fprintf(stderr, "Unexpected primary key column for %s\n", table);
			return 1;
		}
	}
	if (retcode != SQL_NO_DATA_FOUND || i != nkeys) {
		fprintf(stderr, "SQLPrimaryKeys returned %d rows for %s, expected %d\n", i, table, nkeys);
		return 1;
	}
	SQLFreeStmt(hstmt, SQL_CLOSE);
	return 0;
}

static int test_primary_keys(HDBC hdbc, HSTMT hstmt)
{
	const char *order_details[] = { "OrderID", "ProductID" };
	const char *orders[] = { "OrderID" };
	SQLUSMALLINT exists = SQL_FALSE;

	printf("\nTesting SQLPrimaryKeys (issue #431)...\n");
	SQLGetFunctions(hdbc, SQL_API_SQLPRIMARYKEYS, &exists);
	if (exists != SQL_TRUE) {
		fprintf(stderr, "SQLGetFunctions does not report SQLPrimaryKeys\n");
		return 1;
	}
	if (check_primary_keys(hstmt, "Order Details", 2, order_details)
			|| check_primary_keys(hstmt, "orders", 1, orders)
			|| check_primary_keys(hstmt, "No such table", 0, NULL))
		return 1;
	printf("SQLPrimaryKeys test passed.\n");
	return 0;
}

/* Catalog functions: non-ASCII names must come back as UTF-8, and each
 * call must replace the previous result set of the statement */
static int test_catalog(HSTMT hstmt)
{
	SQLCHAR name[128];
	SQLSMALLINT ncols = 0;
	SQLLEN len;
	int found = 0, rows = 0;

	printf("\nTesting catalog functions...\n");
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND);

	/* leave a result set open: SQLTables must discard it */
	if (SQLExecDirect(hstmt, (SQLCHAR *)"select * from Shippers", SQL_NTS) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLExecDirect");
		return 1;
	}
	if (SQLTables(hstmt, NULL, 0, NULL, 0, NULL, 0, NULL, 0) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLTables");
		return 1;
	}
	SQLNumResultCols(hstmt, &ncols);
	if (ncols != 5) {
		fprintf(stderr, "SQLTables returned %d columns, expected 5\n", ncols);
		return 1;
	}
	while (SQLFetch(hstmt) == SQL_SUCCESS) {
		SQLGetData(hstmt, 3, SQL_C_CHAR, name, sizeof(name), &len);
		if (strcmp((char *)name, "Ums\xc3\xa4tze") == 0)
			found = 1;
	}
	if (!found) {
		fprintf(stderr, "SQLTables did not return Ums\xc3\xa4tze\n");
		return 1;
	}

	if (SQLColumns(hstmt, NULL, 0, NULL, 0, (SQLCHAR *)"Ums\xc3\xa4tze", SQL_NTS, NULL, 0) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLColumns");
		return 1;
	}
	SQLNumResultCols(hstmt, &ncols);
	if (ncols != 18) {
		fprintf(stderr, "SQLColumns returned %d columns, expected 18\n", ncols);
		return 1;
	}
	while (SQLFetch(hstmt) == SQL_SUCCESS) {
		SQLGetData(hstmt, 3, SQL_C_CHAR, name, sizeof(name), &len);
		if (strcmp((char *)name, "Ums\xc3\xa4tze") != 0) {
			fprintf(stderr, "SQLColumns returned table name '%s'\n", name);
			return 1;
		}
		rows++;
	}
	if (rows == 0) {
		fprintf(stderr, "SQLColumns returned no columns\n");
		return 1;
	}
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Catalog test passed (%d columns).\n", rows);
	return 0;
}

/* Column aliases and qualified names (issues #432, #360) */
static int test_aliases(HSTMT hstmt)
{
	const char *names[] = { "id", "CompanyName", "name2" };
	const char *bases[] = { "ShipperID", "CompanyName", "CompanyName" };
	SQLCHAR name[64], v2[64], v3[64];
	SQLSMALLINT len, type, scale, nullable, ncols = 0, i;
	SQLULEN size;
	SQLLEN ind, num;
	SQLINTEGER id = 0;

	printf("\nTesting column aliases...\n");
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND);
	if (SQLExecDirect(hstmt, (SQLCHAR *)"SELECT s.ShipperID AS id, [s].[CompanyName], "
				"\"s\".CompanyName name2 FROM Shippers AS s WHERE s.ShipperID = 2",
				SQL_NTS) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLExecDirect");
		return 1;
	}
	SQLNumResultCols(hstmt, &ncols);
	if (ncols != 3) {
		fprintf(stderr, "%d result columns, expected 3\n", ncols);
		return 1;
	}
	for (i = 1; i <= ncols; i++) {
		if (SQLDescribeCol(hstmt, i, name, sizeof(name), &len, &type, &size, &scale, &nullable) != SQL_SUCCESS
				|| strcmp((char *)name, names[i-1]) != 0) {
			fprintf(stderr, "SQLDescribeCol(%d) = %s, expected %s\n", i, name, names[i-1]);
			return 1;
		}
		if (SQLColAttributes(hstmt, i, SQL_DESC_LABEL, name, sizeof(name), &len, &num) != SQL_SUCCESS
				|| strcmp((char *)name, names[i-1]) != 0) {
			fprintf(stderr, "SQL_DESC_LABEL(%d) = %s, expected %s\n", i, name, names[i-1]);
			return 1;
		}
		if (SQLColAttributes(hstmt, i, SQL_DESC_BASE_COLUMN_NAME, name, sizeof(name), &len, &num) != SQL_SUCCESS
				|| strcmp((char *)name, bases[i-1]) != 0) {
			fprintf(stderr, "SQL_DESC_BASE_COLUMN_NAME(%d) = %s, expected %s\n", i, name, bases[i-1]);
			return 1;
		}
		printf("  column %d: %s (%s)\n", i, names[i-1], name);
	}
	if (SQLFetch(hstmt) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLFetch");
		return 1;
	}
	SQLGetData(hstmt, 1, SQL_C_SLONG, &id, sizeof(id), &ind);
	SQLGetData(hstmt, 2, SQL_C_CHAR, v2, sizeof(v2), &ind);
	SQLGetData(hstmt, 3, SQL_C_CHAR, v3, sizeof(v3), &ind);
	if (id != 2 || strcmp((char *)v2, "United Package") != 0 || strcmp((char *)v3, (char *)v2) != 0) {
		fprintf(stderr, "Unexpected row: %d, %s, %s\n", (int)id, v2, v3);
		return 1;
	}
	if (SQLFetch(hstmt) != SQL_NO_DATA_FOUND) {
		fprintf(stderr, "More than one row\n");
		return 1;
	}
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Column alias test passed.\n");
	return 0;
}

/* Precision and scale of exact numeric (currency) columns (issue #311) */
static int test_precision_scale(HSTMT hstmt)
{
	SQLCHAR name[128];
	SQLSMALLINT len, type, scale, nullable;
	SQLULEN size;
	SQLLEN prec_attr = 0, scale_attr = 0, ind;
	SQLINTEGER column_size = 0;
	SQLSMALLINT decimal_digits = 0;
	int found = 0;

	printf("\nTesting precision and scale...\n");
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND);
	if (SQLExecDirect(hstmt, (SQLCHAR *)"SELECT UnitPrice FROM Products", SQL_NTS) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLExecDirect");
		return 1;
	}
	if (SQLDescribeCol(hstmt, 1, name, sizeof(name), &len, &type, &size, &scale, &nullable) != SQL_SUCCESS
			|| type != SQL_DECIMAL || size != 19 || scale != 4) {
		fprintf(stderr, "SQLDescribeCol(UnitPrice) = type %d, size %d, scale %d, expected %d, 19, 4\n",
				type, (int)size, scale, SQL_DECIMAL);
		return 1;
	}
	if (SQLColAttributes(hstmt, 1, SQL_DESC_PRECISION, NULL, 0, NULL, &prec_attr) != SQL_SUCCESS
			|| SQLColAttributes(hstmt, 1, SQL_DESC_SCALE, NULL, 0, NULL, &scale_attr) != SQL_SUCCESS
			|| prec_attr != 19 || scale_attr != 4) {
		fprintf(stderr, "SQL_DESC_PRECISION/SCALE(UnitPrice) = %d, %d, expected 19, 4\n",
				(int)prec_attr, (int)scale_attr);
		return 1;
	}

	if (SQLColumns(hstmt, NULL, 0, NULL, 0, (SQLCHAR *)"Products", SQL_NTS, NULL, 0) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem with SQLColumns");
		return 1;
	}
	while (SQLFetch(hstmt) == SQL_SUCCESS) {
		SQLGetData(hstmt, 4, SQL_C_CHAR, name, sizeof(name), &ind);
		if (strcmp((char *)name, "UnitPrice") != 0)
			continue;
		found = 1;
		SQLGetData(hstmt, 7, SQL_C_SLONG, &column_size, sizeof(column_size), &ind);
		SQLGetData(hstmt, 9, SQL_C_SSHORT, &decimal_digits, sizeof(decimal_digits), &ind);
	}
	if (!found || column_size != 19 || decimal_digits != 4) {
		fprintf(stderr, "SQLColumns(UnitPrice) = COLUMN_SIZE %d, DECIMAL_DIGITS %d, expected 19, 4\n",
				(int)column_size, decimal_digits);
		return 1;
	}
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Precision and scale test passed.\n");
	return 0;
}

/* Fetch Products.UnitPrice (21.35) of product 5 */
static int fetch_price(HSTMT hstmt)
{
	SQLFreeStmt(hstmt, SQL_CLOSE);
	if (SQLExecDirect(hstmt, (SQLCHAR *)"SELECT UnitPrice FROM Products WHERE ProductID = 5", SQL_NTS) != SQL_SUCCESS
			|| SQLFetch(hstmt) != SQL_SUCCESS) {
		printStatementError(hstmt, "problem fetching UnitPrice");
		return 1;
	}
	return 0;
}

static int check_sqlstate(HSTMT hstmt, const char *what, const char *expected)
{
	SQLCHAR state[6] = "", msg[256] = "";
	SQLINTEGER native;
	SQLSMALLINT len;

	if (SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, state, &native, msg, sizeof(msg), &len) != SQL_SUCCESS
			|| strcmp((char *)state, expected) != 0) {
		fprintf(stderr, "%s: SQLSTATE '%s', expected %s\n", what, state, expected);
		return 1;
	}
	printf("  %s: %s %s\n", what, state, msg);
	return 0;
}

/* Converting currency values to numeric C types */
static int test_exact_numeric_conversions(HSTMT hstmt)
{
	SQLCHAR buf[4], state[6];
	SQL_NUMERIC_STRUCT ns;
	SQLLEN ind, disp = 0;
	double d = 0;
	SQLINTEGER l = 0;
	SQLBIGINT big = 0;
	SQLRETURN ret;

	printf("\nTesting currency conversions...\n");
	SQLFreeStmt(hstmt, SQL_UNBIND);

	if (fetch_price(hstmt))
		return 1;
	if (SQLColAttributes(hstmt, 1, SQL_DESC_DISPLAY_SIZE, NULL, 0, NULL, &disp) != SQL_SUCCESS || disp != 21) {
		fprintf(stderr, "SQL_DESC_DISPLAY_SIZE(UnitPrice) = %d, expected 21\n", (int)disp);
		return 1;
	}
	if (SQLGetData(hstmt, 1, SQL_C_DOUBLE, &d, 0, &ind) != SQL_SUCCESS || d != 21.35 || ind != sizeof(double)) {
		fprintf(stderr, "SQL_C_DOUBLE: %g (%d), expected 21.35\n", d, (int)ind);
		return 1;
	}

	if (fetch_price(hstmt))
		return 1;
	ret = SQLGetData(hstmt, 1, SQL_C_SLONG, &l, sizeof(l), &ind);
	if (ret != SQL_SUCCESS_WITH_INFO || l != 21 || ind != sizeof(SQLINTEGER)) {
		fprintf(stderr, "SQL_C_SLONG: %d (%d), returned %d, expected 21\n", (int)l, (int)ind, ret);
		return 1;
	}
	if (check_sqlstate(hstmt, "SQL_C_SLONG", "01S07"))
		return 1;

	if (fetch_price(hstmt))
		return 1;
	if (SQLGetData(hstmt, 1, SQL_C_SBIGINT, &big, sizeof(big), &ind) != SQL_SUCCESS_WITH_INFO || big != 21) {
		fprintf(stderr, "SQL_C_SBIGINT: %d, expected 21\n", (int)big);
		return 1;
	}
	SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, state, NULL, NULL, 0, NULL);

	if (fetch_price(hstmt))
		return 1;
	memset(&ns, 0, sizeof(ns));
	if (SQLGetData(hstmt, 1, SQL_C_NUMERIC, &ns, sizeof(ns), &ind) != SQL_SUCCESS
			|| ns.precision != 19 || ns.scale != 4 || ns.sign != 1
			|| ns.val[0] != (213500 & 0xFF) || ns.val[1] != ((213500 >> 8) & 0xFF)
			|| ns.val[2] != (213500 >> 16) || ns.val[3] != 0) {
		fprintf(stderr, "SQL_C_NUMERIC: precision %d, scale %d, sign %d, val %02x%02x%02x%02x\n",
				ns.precision, ns.scale, ns.sign, ns.val[0], ns.val[1], ns.val[2], ns.val[3]);
		return 1;
	}

	/* Conversions to other types are refused rather than writing text */
	if (fetch_price(hstmt))
		return 1;
	if (SQLGetData(hstmt, 1, SQL_C_TYPE_DATE, &d, sizeof(d), &ind) != SQL_ERROR) {
		fprintf(stderr, "SQL_C_TYPE_DATE did not fail\n");
		return 1;
	}
	if (check_sqlstate(hstmt, "SQL_C_TYPE_DATE", "07006"))
		return 1;

	/* Truncation is reported by SQLError */
	if (fetch_price(hstmt))
		return 1;
	if (SQLGetData(hstmt, 1, SQL_C_CHAR, buf, sizeof(buf), &ind) != SQL_SUCCESS_WITH_INFO
			|| strcmp((char *)buf, "21.") != 0) {
		fprintf(stderr, "SQL_C_CHAR into 4 bytes: '%s'\n", buf);
		return 1;
	}
	if (check_sqlstate(hstmt, "SQL_C_CHAR into 4 bytes", "01004"))
		return 1;
	if (SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, state, NULL, NULL, 0, NULL) != SQL_NO_DATA_FOUND) {
		fprintf(stderr, "SQLError reported the same diagnostic twice\n");
		return 1;
	}

	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Currency conversion test passed.\n");
	return 0;
}

/* Execute the prepared statement, return the number of rows, or -1 */
static int execute_count(HSTMT hstmt, const char *what)
{
	int n = 0;

	SQLFreeStmt(hstmt, SQL_CLOSE);
	if (SQLExecute(hstmt) != SQL_SUCCESS) {
		printStatementError(hstmt, (char *)what);
		return -1;
	}
	while (SQLFetch(hstmt) == SQL_SUCCESS)
		n++;
	return n;
}

static int check_count(HSTMT hstmt, const char *what, int expected)
{
	int n = execute_count(hstmt, what);
	printf("  %s: %d rows\n", what, n);
	if (n != expected) {
		fprintf(stderr, "%s: %d rows, expected %d\n", what, n, expected);
		return 1;
	}
	return 0;
}

/* Number of rows returned by a statement without parameters */
static int literal_count(HSTMT hstmt, const char *query)
{
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	if (SQLPrepare(hstmt, (SQLCHAR *)query, SQL_NTS) != SQL_SUCCESS)
		return -1;
	return execute_count(hstmt, query);
}

/* Query parameters (issue #428) */
static int test_params(HDBC hdbc, HSTMT hstmt)
{
	SQLUSMALLINT exists = SQL_FALSE;
	SQLSMALLINT nparams = -1, type, scale, nullable;
	SQLULEN size;
	SQLINTEGER id = 2;
	SQLBIGINT big = 10248;
	SQLDOUBLE freight = 500.5;
	SQLCHAR name[64], text[32];
	SQLWCHAR wtext[32];
	SQLLEN ind, len, name_ind;
	DATE_STRUCT date = { 1996, 5, 2 };
	TIMESTAMP_STRUCT ts1 = { 1996, 1, 1, 0, 0, 0, 0 }, ts2 = { 1996, 1, 31, 23, 59, 59, 0 };
	SQLRETURN ret;
	const char *s;
	int i, expected;

	printf("\nTesting query parameters (issue #428)...\n");
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND);
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);

	SQLGetFunctions(hdbc, SQL_API_SQLBINDPARAMETER, &exists);
	if (exists != SQL_TRUE) {
		fprintf(stderr, "SQLGetFunctions does not report SQLBindParameter\n");
		return 1;
	}
	SQLGetFunctions(hdbc, SQL_API_SQLNUMPARAMS, &exists);
	if (exists != SQL_TRUE) {
		fprintf(stderr, "SQLGetFunctions does not report SQLNumParams\n");
		return 1;
	}

	/* Question marks in strings and names are not parameters */
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT * FROM Shippers WHERE CompanyName = '?' "
			"OR [a?b] IN (?, ?) OR \"c?\" = ?", SQL_NTS);
	SQLNumParams(hstmt, &nparams);
	if (nparams != 3) {
		fprintf(stderr, "SQLNumParams returned %d, expected 3\n", nparams);
		return 1;
	}
	if (expect_state(hstmt, SQLDescribeParam(hstmt, 4, &type, &size, &scale, &nullable),
				SQL_ERROR, "07009", "SQLDescribeParam(4)"))
		return 1;

	/* Integer, re-executed with another value */
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT CompanyName FROM Shippers WHERE ShipperID = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &id, 0, NULL);
	if (SQLDescribeParam(hstmt, 1, &type, &size, &scale, &nullable) != SQL_SUCCESS || type != SQL_INTEGER) {
		fprintf(stderr, "SQLDescribeParam(1) returned type %d\n", type);
		return 1;
	}
	SQLBindCol(hstmt, 1, SQL_C_CHAR, name, sizeof(name), &name_ind);
	for (i = 0; i < 2; i++) {
		const char *names[] = { "United Package", "Federal Shipping" };
		SQLFreeStmt(hstmt, SQL_CLOSE);
		if (SQLExecute(hstmt) != SQL_SUCCESS || SQLFetch(hstmt) != SQL_SUCCESS) {
			printStatementError(hstmt, "problem with the integer parameter");
			return 1;
		}
		printf("  ShipperID = %d: %s\n", (int)id, name);
		if (strcmp((char *)name, names[i]) != 0 || SQLFetch(hstmt) != SQL_NO_DATA_FOUND) {
			fprintf(stderr, "Unexpected result for ShipperID = %d\n", (int)id);
			return 1;
		}
		id = 3;
	}
	SQLFreeStmt(hstmt, SQL_UNBIND);

	/* Strings: the quote must not need escaping; a length instead of
	 * SQL_NTS; a wide string */
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT CustomerID FROM Customers WHERE CompanyName = ?", SQL_NTS);
	strcpy((char *)text, "Bon app'");
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR, 40, 0, text, sizeof(text), NULL);
	if (check_count(hstmt, "CompanyName = \"Bon app'\" (null terminated)", 1))
		return 1;
	strcpy((char *)text, "Bon app'XYZ");
	len = 8;
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR, 40, 0, text, sizeof(text), &len);
	if (check_count(hstmt, "CompanyName = \"Bon app'\" (length 8)", 1))
		return 1;
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT ShipperID FROM Shippers WHERE CompanyName LIKE ?", SQL_NTS);
	for (s = "%Express", i = 0; ; i++) {
		wtext[i] = s[i];
		if (!s[i])
			break;
	}
	len = SQL_NTS;
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_WCHAR, SQL_WVARCHAR, 40, 0, wtext, sizeof(wtext), &len);
	if (check_count(hstmt, "CompanyName LIKE '%Express' (SQL_C_WCHAR)", 1))
		return 1;

	/* Big integer, double, date and timestamps */
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT OrderID FROM Orders WHERE OrderID = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_SBIGINT, SQL_BIGINT, 0, 0, &big, 0, NULL);
	if (check_count(hstmt, "OrderID = 10248 (SQL_C_SBIGINT)", 1))
		return 1;
	expected = literal_count(hstmt, "SELECT OrderID FROM Orders WHERE Freight > 500.5");
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT OrderID FROM Orders WHERE Freight > ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_DOUBLE, SQL_DOUBLE, 0, 0, &freight, 0, NULL);
	if (expected <= 0 || check_count(hstmt, "Freight > 500.5 (SQL_C_DOUBLE)", expected))
		return 1;
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT OrderID FROM Orders WHERE OrderDate = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_TYPE_DATE, SQL_TYPE_DATE, 0, 0, &date, 0, NULL);
	if (check_count(hstmt, "OrderDate = 1996-05-02 (SQL_C_TYPE_DATE)", 3))
		return 1;
	expected = literal_count(hstmt, "SELECT OrderID FROM Orders WHERE OrderDate >= #1/1/1996# AND OrderDate < #2/1/1996#");
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT OrderID FROM Orders WHERE OrderDate BETWEEN ? AND ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_TYPE_TIMESTAMP, SQL_TYPE_TIMESTAMP, 0, 0, &ts1, 0, NULL);
	SQLBindParameter(hstmt, 2, SQL_PARAM_INPUT, SQL_C_TYPE_TIMESTAMP, SQL_TYPE_TIMESTAMP, 0, 0, &ts2, 0, NULL);
	if (expected <= 0 || check_count(hstmt, "OrderDate BETWEEN two timestamps", expected))
		return 1;

	/* NULL: comparisons are unknown, whichever way */
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	ind = SQL_NULL_DATA;
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT OrderID FROM Orders WHERE ShipRegion = ? OR NOT ShipRegion = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR, 15, 0, text, sizeof(text), &ind);
	SQLBindParameter(hstmt, 2, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR, 15, 0, text, sizeof(text), &ind);
	if (check_count(hstmt, "ShipRegion = NULL OR NOT ShipRegion = NULL", 0))
		return 1;

	/* An unbound parameter */
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT * FROM Shippers WHERE ShipperID = ? AND CompanyName = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &id, 0, NULL);
	ret = SQLExecute(hstmt);
	if (expect_state(hstmt, ret, SQL_ERROR, "07002", "SQLExecute with an unbound parameter"))
		return 1;

	/* A parameter that can't be compared with the column */
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	strcpy((char *)text, "two");
	SQLPrepare(hstmt, (SQLCHAR *)"SELECT * FROM Shippers WHERE ShipperID = ?", SQL_NTS);
	SQLBindParameter(hstmt, 1, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR, 10, 0, text, sizeof(text), NULL);
	ret = SQLExecute(hstmt);
	if (expect_state(hstmt, ret, SQL_ERROR, "42000", "SQLExecute with ShipperID = 'two'"))
		return 1;

	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_RESET_PARAMS);
	printf("Query parameter test passed.\n");
	return 0;
}

static int exec_and_fetch(HSTMT hstmt, const char *sql)
{
	SQLFreeStmt(hstmt, SQL_CLOSE);
	SQLFreeStmt(hstmt, SQL_UNBIND);
	if (SQLExecDirect(hstmt, (SQLCHAR *)sql, SQL_NTS) != SQL_SUCCESS
			|| SQLFetch(hstmt) != SQL_SUCCESS) {
		printStatementError(hstmt, (char *)sql);
		return 1;
	}
	return 0;
}

/* SQLGetData must write no more than the requested C type (or cbValueMax) holds.
 * buf[] is filled with 0xA5, so a write past the value shows without a sanitizer. */
static int check_get_data(HSTMT hstmt, const char *what, SQLSMALLINT ctype, SQLLEN max,
		SQLRETURN expected_ret, const void *expected, size_t expected_len, SQLLEN expected_ind)
{
	union { SQLCHAR b[64]; double align; } buf;
	SQLLEN ind = 0;
	SQLRETURN ret;
	size_t i;

	memset(buf.b, 0xA5, sizeof(buf.b));
	ret = SQLGetData(hstmt, 1, ctype, buf.b, max, &ind);
	if (ret != expected_ret) {
		fprintf(stderr, "%s: returned %d, expected %d\n", what, ret, expected_ret);
		return 1;
	}
	if (memcmp(buf.b, expected, expected_len) != 0) {
		fprintf(stderr, "%s: unexpected value\n", what);
		return 1;
	}
	for (i = expected_len; i < sizeof(buf.b); i++) {
		if (buf.b[i] != 0xA5) {
			fprintf(stderr, "%s: byte %d was overwritten, only %d expected\n",
					what, (int)i, (int)expected_len);
			return 1;
		}
	}
	if (ind != expected_ind) {
		fprintf(stderr, "%s: length %d, expected %d\n", what, (int)ind, (int)expected_ind);
		return 1;
	}
	printf("  %s: %d bytes written\n", what, (int)expected_len);
	return 0;
}

/* Boolean columns are described as SQL_BIT, whose C type is one byte */
static int test_get_data_bool(HSTMT hstmt)
{
	const SQLCHAR bit = 1;
	const SQLSMALLINT num = 1;
	const SQLWCHAR wide[2] = { '1', 0 };
	SQLCHAR name[64], bound[4];
	SQLLEN ind = 0;
	SQLSMALLINT len, type, scale, nullable;
	SQLULEN size;

	printf("\nTesting SQLGetData on a boolean column...\n");
	if (exec_and_fetch(hstmt, "SELECT Discontinued FROM Products WHERE ProductID = 5"))
		return 1;
	if (check_get_data(hstmt, "SQL_C_BIT", SQL_C_BIT, 1, SQL_SUCCESS, &bit, 1, 1)
			|| check_get_data(hstmt, "SQL_C_BIT, length 0 (ignored)", SQL_C_BIT, 0, SQL_SUCCESS, &bit, 1, 1)
			|| check_get_data(hstmt, "SQL_C_DEFAULT", SQL_C_DEFAULT, 1, SQL_SUCCESS, &bit, 1, 1)
			|| check_get_data(hstmt, "SQL_C_SSHORT", SQL_C_SSHORT, sizeof(num), SQL_SUCCESS, &num, sizeof(num), sizeof(num))
			|| check_get_data(hstmt, "SQL_C_BINARY", SQL_C_BINARY, 1, SQL_SUCCESS, &bit, 1, 1)
			|| check_get_data(hstmt, "SQL_C_CHAR", SQL_C_CHAR, 2, SQL_SUCCESS, "1", 2, 1)
			|| check_get_data(hstmt, "SQL_C_WCHAR", SQL_C_WCHAR, sizeof(wide), SQL_SUCCESS, wide, sizeof(wide), sizeof(SQLWCHAR))
			|| check_get_data(hstmt, "SQL_C_CHAR into 1 byte", SQL_C_CHAR, 1, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "SQL_C_CHAR into 1 byte", "22003")
			|| check_get_data(hstmt, "SQL_C_CHAR, length -1", SQL_C_CHAR, -1, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "SQL_C_CHAR, length -1", "HY090")
			|| check_get_data(hstmt, "SQL_C_BINARY into 0 bytes", SQL_C_BINARY, 0, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "SQL_C_BINARY into 0 bytes", "22003"))
		return 1;
	if (SQLDescribeCol(hstmt, 1, name, sizeof(name), &len, &type, &size, &scale, &nullable) != SQL_SUCCESS
			|| type != SQL_BIT || size != 1) {
		fprintf(stderr, "SQLDescribeCol(Discontinued) = type %d, size %d, expected %d, 1\n",
				type, (int)size, SQL_BIT);
		return 1;
	}
	/* SQLFetch stores a bound column the same way */
	memset(bound, 0xA5, sizeof(bound));
	SQLFreeStmt(hstmt, SQL_CLOSE);
	if (SQLExecDirect(hstmt, (SQLCHAR *)"SELECT Discontinued FROM Products WHERE ProductID = 5", SQL_NTS) != SQL_SUCCESS
			|| SQLBindCol(hstmt, 1, SQL_C_BIT, bound, 1, &ind) != SQL_SUCCESS
			|| SQLFetch(hstmt) != SQL_SUCCESS) {
		printStatementError(hstmt, "bound SQL_C_BIT");
		return 1;
	}
	if (bound[0] != 1 || bound[1] != 0xA5 || ind != 1) {
		fprintf(stderr, "bound SQL_C_BIT: bytes %02x %02x, length %d\n", bound[0], bound[1], (int)ind);
		return 1;
	}
	if (check_get_data(hstmt, "SQL_ARD_TYPE", SQL_ARD_TYPE, 1, SQL_SUCCESS, &bit, 1, 1))
		return 1;
	/* an integer column fits in a bit only if it holds 0 or 1 */
	if (exec_and_fetch(hstmt, "SELECT ProductID FROM Products WHERE ProductID = 1")
			|| check_get_data(hstmt, "1 as SQL_C_BIT", SQL_C_BIT, 1, SQL_SUCCESS, &bit, 1, 1)
			|| exec_and_fetch(hstmt, "SELECT ProductID FROM Products WHERE ProductID = 5")
			|| check_get_data(hstmt, "5 as SQL_C_BIT", SQL_C_BIT, 1, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "5 as SQL_C_BIT", "22003"))
		return 1;
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Boolean column test passed.\n");
	return 0;
}

/* Date/Time columns must be returned in the structure the caller asked for */
static int test_get_data_datetime(HSTMT hstmt)
{
	DATE_STRUCT date;
	TIME_STRUCT time;
	TIMESTAMP_STRUCT ts;

	memset(&date, 0, sizeof(date));
	memset(&time, 0, sizeof(time));
	memset(&ts, 0, sizeof(ts));
	ts.year = date.year = 1994;
	ts.month = date.month = 8;
	ts.day = date.day = 4;

	printf("\nTesting SQLGetData on a Date/Time column...\n");
	if (exec_and_fetch(hstmt, "SELECT OrderDate FROM Orders WHERE OrderID = 10248"))
		return 1;
	if (check_get_data(hstmt, "SQL_C_TYPE_DATE", SQL_C_TYPE_DATE, sizeof(date), SQL_SUCCESS, &date, sizeof(date), sizeof(date))
			|| check_get_data(hstmt, "SQL_C_TYPE_TIME", SQL_C_TYPE_TIME, sizeof(time), SQL_SUCCESS, &time, sizeof(time), sizeof(time))
			|| check_get_data(hstmt, "SQL_C_TYPE_TIMESTAMP", SQL_C_TYPE_TIMESTAMP, sizeof(ts), SQL_SUCCESS, &ts, sizeof(ts), sizeof(ts))
			|| check_get_data(hstmt, "SQL_C_BINARY", SQL_C_BINARY, sizeof(ts), SQL_SUCCESS, &ts, sizeof(ts), sizeof(ts))
			|| check_get_data(hstmt, "SQL_C_BINARY into 4 bytes", SQL_C_BINARY, 4, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "SQL_C_BINARY into 4 bytes", "22003")
			|| check_get_data(hstmt, "SQL_C_SLONG", SQL_C_SLONG, 4, SQL_ERROR, "", 0, 0)
			|| check_sqlstate(hstmt, "SQL_C_SLONG", "07006"))
		return 1;
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Date/Time column test passed.\n");
	return 0;
}

/* A buffer smaller than one SQLWCHAR has no room for the terminator */
static int test_get_data_short_wchar(HSTMT hstmt)
{
	printf("\nTesting SQLGetData with a 1 byte SQL_C_WCHAR buffer...\n");
	if (exec_and_fetch(hstmt, "SELECT CompanyName FROM Shippers WHERE ShipperID = 2"))
		return 1;
	if (check_get_data(hstmt, "SQL_C_WCHAR into 1 byte", SQL_C_WCHAR, 1, SQL_SUCCESS_WITH_INFO, "", 0, 14 * sizeof(SQLWCHAR))
			|| check_sqlstate(hstmt, "SQL_C_WCHAR into 1 byte", "01004"))
		return 1;
	SQLFreeStmt(hstmt, SQL_CLOSE);
	printf("Short SQL_C_WCHAR buffer test passed.\n");
	return 0;
}

int main(int argc, char **argv)
{
int i;

	if (test_unicode_conversion())
		return 1;

	retcode = SQLAllocEnv(&henv);
	if (retcode != SQL_SUCCESS) {
		fprintf(stderr,"SQLAllocEnv failed: %d\n", retcode);
		return 1;
	}
	
	if (SQLAllocConnect(henv, &hdbc) != SQL_SUCCESS)
	{
		UCHAR  szSqlState[6];
		UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
		SQLINTEGER dwNativeError;
		SWORD  wErrorMsg;

		SQLError(henv, SQL_NULL_HDBC, SQL_NULL_HSTMT, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

		fprintf(stderr,"problem with SQLAllocConnect\n%s\n%s\n", 
			szSqlState, szErrorMsg);
		return 1;
	}


	retcode = SQLSetConnectOption(hdbc, SQL_ACCESS_MODE, SQL_MODE_READ_ONLY);
	if (retcode != SQL_SUCCESS && retcode != SQL_SUCCESS_WITH_INFO)
	{
		UCHAR  szSqlState[6];
		UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
		SQLINTEGER dwNativeError;
		SWORD  wErrorMsg;

		SQLError(SQL_NULL_HENV, hdbc, SQL_NULL_HSTMT, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

		fprintf(stderr,"problem with SQLSetConnectOption\n%s\n%s\n",
			szSqlState, szErrorMsg);
		return 1;
	}

	retcode = SQLSetConnectOption(hdbc, SQL_AUTOCOMMIT, SQL_AUTOCOMMIT_ON);
	if (retcode != SQL_SUCCESS && retcode != SQL_SUCCESS_WITH_INFO)
	{
		UCHAR  szSqlState[6];
		UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
		SQLINTEGER dwNativeError;
		SWORD  wErrorMsg;

		SQLError(SQL_NULL_HENV, hdbc, SQL_NULL_HSTMT, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

		fprintf(stderr,"problem with SQLSetConnectOption\n%s\n%s\n",
			szSqlState, szErrorMsg);
		return 1;
	}


	retcode = SQLDriverConnect(hdbc, NULL,
            (UCHAR *)"DBQ=nwind.mdb", SQL_NTS,
            NULL, 0, NULL, SQL_DRIVER_NOPROMPT);
	if (retcode != SQL_SUCCESS && retcode != SQL_SUCCESS_WITH_INFO)
	{
		UCHAR  szSqlState[6];
		UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
		SQLINTEGER dwNativeError;
		SWORD  wErrorMsg;

		SQLError(SQL_NULL_HENV, hdbc, SQL_NULL_HSTMT, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

		fprintf(stderr,"problem with SQLConnect\n%s\n%s\n",
			szSqlState, szErrorMsg);
		return 1;
	}


	if (SQLAllocStmt(hdbc, &hstmt)!= SQL_SUCCESS)
	{
		UCHAR  szSqlState[6];
		UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
		SQLINTEGER dwNativeError;
		SWORD  wErrorMsg;

		SQLError(SQL_NULL_HENV, hdbc, SQL_NULL_HSTMT, 
			szSqlState, &dwNativeError, szErrorMsg,
			SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

		fprintf(stderr,"problem with SQLAllocStmt\n%s\n%s\n",
			szSqlState, szErrorMsg);
		return 1;
	}

	/* Prepare the SQL statement with parameter markers. */

	retcode = SQLPrepare(hstmt,
 	       (unsigned char *)"select * from Shippers", 
			SQL_NTS);
			  
	if (retcode == SQL_SUCCESS || retcode == SQL_SUCCESS_WITH_INFO) 
	{
		long id_value;
		UCHAR  szCol1[60];
		SQLLEN length;

		printf("excecuting first statement\n");
		retcode = SQLExecute(hstmt);         
		if (retcode != SQL_SUCCESS) {
			UCHAR  szSqlState[6];
			UCHAR  szErrorMsg[SQL_MAX_MESSAGE_LENGTH];
			SQLINTEGER dwNativeError;
			SWORD  wErrorMsg;

			SQLError(SQL_NULL_HENV, SQL_NULL_HDBC, hstmt, 
				szSqlState, &dwNativeError, szErrorMsg,
				SQL_MAX_MESSAGE_LENGTH-1, &wErrorMsg);

			fprintf(stderr,"problem with SQLExecute\n%s\n%s\n",
				szSqlState, szErrorMsg);
			return 1;
		}		
		/* Column names: SQLDescribeCol reports the length in characters,
		 * SQLColAttributes reports it in bytes (issue #357). For the ANSI
		 * driver these are equal to strlen(name). */
		{
			SQLSMALLINT ncols = 0, icol;
			SQLNumResultCols(hstmt, &ncols);
			for (icol = 1; icol <= ncols; icol++) {
				UCHAR name1[64], name2[64];
				SQLSMALLINT len1 = -1, len2 = -1, type, scale, nullable;
				SQLULEN size;
				SQLLEN num;
				retcode = SQLDescribeCol(hstmt, icol, name1, sizeof(name1), &len1,
						&type, &size, &scale, &nullable);
				if (retcode != SQL_SUCCESS) {
					printStatementError(hstmt, "problem with SQLDescribeCol");
					return 1;
				}
				retcode = SQLColAttributes(hstmt, icol, SQL_COLUMN_NAME, name2, sizeof(name2), &len2, &num);
				if (retcode != SQL_SUCCESS) {
					printStatementError(hstmt, "problem with SQLColAttributes");
					return 1;
				}
				printf("column %d: SQLDescribeCol=\"%s\" (%d) SQLColAttributes=\"%s\" (%d)\n",
						icol, name1, len1, name2, len2);
				if (strcmp((char *)name1, (char *)name2) != 0
						|| len1 != (SQLSMALLINT)strlen((char *)name1)
						|| len2 != (SQLSMALLINT)strlen((char *)name2)) {
					fprintf(stderr, "column name / length mismatch for column %d\n", icol);
					return 1;
				}
			}
		}

		SQLBindCol(hstmt, 1, SQL_C_LONG, &id_value, sizeof(id_value), NULL);
		SQLBindCol(hstmt, 3, SQL_CHAR, szCol1, sizeof(szCol1), &length);
	
		/* Execute statement with first row. */

		i=0;
		while ((retcode = SQLFetch(hstmt)) == SQL_SUCCESS)
		{
			i++;
			printf("%d: id = %ld  szCol1 = %s (%d)\n", i, id_value, szCol1, (int)length);
		}
		if (retcode != SQL_NO_DATA_FOUND)
		{
			printStatementError(hstmt, "problem with SQLFetch");
			return 1;
		}
	}		
	printf("Done\n");

	/* Test for issue #458: MDB_FLOAT should map to SQL_REAL, not SQL_FLOAT
	 * This tests the fix in _odbc_get_client_type() where MDB_FLOAT
	 * columns return SQL_REAL (7) instead of SQL_FLOAT (6).
	 * Single-precision floats in MS Access (Single/MDB_FLOAT) must map to
	 * SQL_REAL for correct value interpretation.
	 */
	printf("\nTesting column type mapping (issue #458)...\n");

	/* Reset statement for new query */
	SQLFreeStmt(hstmt, SQL_CLOSE);

	/* Query Order Details table - the Discount column is typically Single (MDB_FLOAT) */
	retcode = SQLPrepare(hstmt,
		(unsigned char *)"select * from [Order Details]",
		SQL_NTS);

	if (retcode == SQL_SUCCESS || retcode == SQL_SUCCESS_WITH_INFO)
	{
		retcode = SQLExecute(hstmt);
		if (retcode == SQL_SUCCESS || retcode == SQL_SUCCESS_WITH_INFO)
		{
			SQLSMALLINT numCols;
			SQLNumResultCols(hstmt, &numCols);

			printf("Checking column types for Order Details (%d columns):\n", numCols);

			for (i = 1; i <= numCols; i++)
			{
				SQLLEN colType = 0;
				SQLSMALLINT nameLen = 0;
				SQLCHAR colName[128] = {0};

				/* Get column name - use ODBC 2.x SQLColAttributes */
				SQLColAttributes(hstmt, i, SQL_COLUMN_NAME, colName, sizeof(colName), &nameLen, NULL);

				/* Get column type */
				SQLColAttributes(hstmt, i, SQL_COLUMN_TYPE, NULL, 0, NULL, &colType);

				printf("  Column %d (%s): SQL type = %ld", i, colName, (long)colType);

				/* SQL_REAL = 7, SQL_FLOAT = 6, SQL_DOUBLE = 8 */
				if (colType == SQL_REAL) {
					printf(" (SQL_REAL - correct for Single/MDB_FLOAT)\n");
				} else if (colType == SQL_FLOAT) {
					/* This would indicate the bug is present */
					fprintf(stderr, "\nERROR: Column %s returned SQL_FLOAT (%ld) instead of SQL_REAL (%d)!\n",
						colName, (long)colType, SQL_REAL);
					fprintf(stderr, "This indicates issue #458 is not fixed.\n");
					return 1;
				} else if (colType == SQL_DOUBLE) {
					printf(" (SQL_DOUBLE - correct for Double/MDB_DOUBLE)\n");
				} else {
					printf("\n");
				}
			}
			printf("Column type mapping test passed.\n");
		}
		else
		{
			/* Order Details table might not exist in all test databases */
			printStatementError(hstmt, "Note: Order Details query failed (table may not exist)");
			printf("Skipping column type test (Order Details table not available)\n");
		}
	}
	else
	{
		printf("Skipping column type test (prepare failed)\n");
	}

	printf("Done\n");

	if (test_stmt_attrs(hdbc, hstmt))
		return 1;

	if (test_primary_keys(hdbc, hstmt))
		return 1;

	if (test_catalog(hstmt))
		return 1;

	if (test_aliases(hstmt))
		return 1;

	if (test_precision_scale(hstmt))
		return 1;

	if (test_get_data_bool(hstmt))
		return 1;

	if (test_get_data_datetime(hstmt))
		return 1;

	if (test_get_data_short_wchar(hstmt))
		return 1;

	if (test_exact_numeric_conversions(hstmt))
		return 1;

	if (test_params(hdbc, hstmt))
		return 1;

	return 0;
}
