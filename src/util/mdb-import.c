/* MDB Tools - A library for reading MS Access database file
 * Copyright (C) 2000 Brian Bruns
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <errno.h>

#include "mdbtools.h"
#include "mdbver.h"

#define MAX_ROW_SIZE 4096

void
free_values(MdbField *fields, int num_fields)
{
	int i;

	for (i=0;i<num_fields;i++) {
		if (!fields[i].is_null)
			g_free(fields[i].value);
	}
}
static int
convert_int(char *s, long min, long max, long *value)
{
	char *c;

	errno = 0;
	*value = strtol(s, &c, 10);
	return c == s || *c || errno || *value < min || *value > max;
}
int
convert_field(MdbColumn *col, char *s, MdbField *field)
{
	long value;

	field->colnum = col->col_num;
	field->is_fixed = col->is_fixed;
	field->is_null = 0;
	field->value = NULL;
	field->siz = 0;
	switch (col->col_type) {
		case MDB_TEXT:
			field->value = g_strdup(s);
			field->siz = strlen(s);
			break;
		case MDB_BYTE:
			if (convert_int(s, 0, 255, &value)) return 1;
			field->siz = 1;
			field->value = g_malloc(field->siz);
			((unsigned char *)field->value)[0] = value;
			break;
		case MDB_INT:
			if (convert_int(s, -32768, 32767, &value)) return 1;
			field->siz = mdb_col_fixed_size(col);
			field->value = g_malloc(field->siz);
			mdb_put_int16(field->value, 0, value);
			break;
		case MDB_LONGINT:
			if (convert_int(s, -2147483647L - 1, 2147483647L, &value)) return 1;
			field->siz = mdb_col_fixed_size(col);
			field->value = g_malloc(field->siz);
			mdb_put_int32(field->value, 0, value);
			break;
		case MDB_BOOL:
			/* the value is stored in the null mask, where
			 * "not null" is true */
			if (!strcmp(s, "1")) {
				field->is_null = 0;
			} else if (!strcmp(s, "0")) {
				field->is_null = 1;
			} else {
				fprintf(stderr, "%s is not a valid value for type BOOLEAN\n", s);
				return 1;
			}
			break;
			/*
		case MDB_FLOAT:
			any.d = strtod(s, &c);
			if (*c) return 1;
			field.value = g_malloc(mdb_col_fixed_size(col));
			mdb_put_single(field.value, 0, any.i);
			break;
		case MDB_DOUBLE:
			any.d = strtod(s, &c);
			if (*c) return 1;
			field.value = g_malloc(mdb_col_fixed_size(col));
			mdb_put_double(field.value, 0, any.i);
			break;
		*/
			/*
		case MDB_MONEY:
		case MDB_SDATETIME:
		case MDB_OLE:
		case MDB_MEMO:
		case MDB_REPID:
		case MDB_NUMERIC:
			*/
		default:
			fprintf(stderr,"Conversion of type %02x not supported yet.\n", col->col_type);
			return 1;
			break;
	}
	return 0;
}
int
prep_row(MdbTableDef *table, char *line, MdbField *fields, char *delim)
{
	MdbColumn *col;
	char **sarray, *s;
	unsigned int i, count = 0;
	size_t len = strlen(line);

	/* strip the trailing line ending so it is not a phantom field */
	while (len && (line[len-1] == '\n' || line[len-1] == '\r'))
		line[--len] = '\0';
	/*
	 * pull apart the row and turn it into something respectable
	 */
	g_strdelimit(line, delim, '\n');
	sarray = g_strsplit (line, "\n", 0);
	for (i=0; (s = sarray[i]); i++) {
		if (i >= table->num_cols) {
			fprintf(stderr, "Number of columns in file exceeds number in table.\n");
			g_strfreev(sarray);
			free_values(fields, count);
			return 0;
		}
		col = g_ptr_array_index (table->columns, i);
		if (!strlen(s)) {
			/* empty field: NULL, not a stale field from a
			 * previous row */
			fields[i].colnum = col->col_num;
			fields[i].is_fixed = col->is_fixed;
			fields[i].is_null = 1;
			fields[i].value = NULL;
			/* a NULL still takes up its space in the fixed columns */
			fields[i].siz = col->is_fixed && col->col_type != MDB_BOOL ?
				col->col_size : 0;
			count++;
			continue;
		}
		if (strlen(s) > 1 && s[0]=='"' && s[strlen(s)-1]=='"') {
			s[strlen(s)-1] = '\0';
			memmove(s, s+1, strlen(s));
		}
		printf("field = %s\n", s);
		if (convert_field(col, s, &fields[i])) {
			fprintf(stderr, "Format error in column %d\n", i+1);
			g_strfreev(sarray);
			free_values(fields, count);
			return 0;
		}
		count++;
	}
	g_strfreev(sarray);

	/*
	 * verify number of columns in table against number in row
	 */
	if (count < table->num_cols) {
		fprintf(stderr, "Row has %d columns, but table has %d\n", count, table->num_cols);
		free_values(fields, count);
		return 0;
	}
	return count;
}
int
main(int argc, char **argv)
{
	int i, row;
	MdbHandle *mdb;
	MdbTableDef *table;
	MdbField *fields;
	char line[MAX_ROW_SIZE];
	int num_fields;
	/* doesn't handle tables > 256 columns.  Can that happen? */
	FILE *in;
	char *delimiter = NULL;
	int header_rows = 0;
	int print_mdbver = 0;

	GOptionEntry entries[] = {
		{ "header", 'H', 0, G_OPTION_ARG_INT, &header_rows, "skip <rows> header rows", "row"},
		{ "delimiter", 'd', 0, G_OPTION_ARG_STRING, &delimiter, "Specify a column delimiter", "char"},
		{"version", 0, 0, G_OPTION_ARG_NONE, &print_mdbver, "Show mdbtools version and exit", NULL},
		{ NULL },
	};
	GError *error = NULL;
	GOptionContext *opt_context;

	opt_context = g_option_context_new("<mdbfile> <table> <csvfile> - import data into MDB file");
	g_option_context_add_main_entries(opt_context, entries, NULL /*i18n*/);
	// g_option_context_set_strict_posix(opt_context, TRUE); /* options first, requires glib 2.44 */
	if (!g_option_context_parse (opt_context, &argc, &argv, &error))
	{
		fprintf(stderr, "option parsing failed: %s\n", error->message);
		fputs(g_option_context_get_help(opt_context, TRUE, NULL), stderr);
		exit (1);
	}
	if (print_mdbver) {
		if (argc > 1) {
			fputs(g_option_context_get_help(opt_context, TRUE, NULL), stderr);
		}
		fprintf(stdout,"%s\n", MDB_FULL_VERSION);
		exit(argc > 1);
	}

	if (!delimiter)
		delimiter = g_strdup(",");
	if (argc != 4) {
		fputs("Wrong number of arguments.\n\n", stderr);
		fputs(g_option_context_get_help(opt_context, TRUE, NULL), stderr);
		exit(1);
	}

	if (!(mdb = mdb_open(argv[1], MDB_WRITABLE))) {
		exit(1);
	}
	
	table = mdb_read_table_by_name(mdb, argv[2], MDB_TABLE);
	if (!table) {
		fprintf(stderr, "Table %s not found in database\n", argv[2]);
		exit(1);
	}
	if (!mdb_read_columns(table))
		exit(1);
	/* rows can't be added without updating the indexes */
	if (!mdb_read_indices(table))
		exit(1);
	mdb_rewind_table(table);

	/*
	 * open the CSV file and read any header rows
	 */
	in = fopen(argv[3], "r");
	if (!in) {
		fprintf(stderr, "Can not open file %s\n", argv[3]);
		exit(1);
	}
	for (i=0;i<header_rows;i++)
		if (!fgets(line, sizeof(line), in)) {
			fprintf(stderr, "Error while reading header column #%d. Check -H parameter.\n", i);
			exit(1);
		}

	row = 1;
	fields = calloc(table->num_cols, sizeof(MdbField));
	while (fgets(line, sizeof(line), in)) {
		num_fields = prep_row(table, line, fields, delimiter);
		if (!num_fields) {
			fprintf(stderr, "Aborting import at row %d\n", row);
			exit(1);
		}
		/*
	 	* all the prep work is done, let's add the row
	 	*/
		mdb_insert_row(table, num_fields, fields);
	}

	mdb_free_tabledef(table);
	fclose(in);
	mdb_close(mdb);

	g_option_context_free(opt_context);
	g_free(delimiter);
	free(fields);
	return 0;
}

