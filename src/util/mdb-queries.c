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
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/**************************************************************
	This utility allows you to list the queries in the database
	and dump the SQL associated with a specific query.  
	
	The	idea behind this utility is to eventually allow the 
	results to be piped to mdb-sql allowing a (fairly) simple 
	method to execute queries that are stored in the access
	database.
	
	created by Leonard Leblanc <lleblanc@macroelite.ca>
	(with much help from the other mdb utilities)

	Modified by Evan Miller and added to repository 2020
**************************************************************/
	
#include "mdbtools.h"
#include "mdbver.h"

#define QUERY_BIND_SIZE 200000

/* Join types stored in the Flag column of MSysQueries join rows (attribute 7) */
#define QUERY_JOIN_INNER 1
#define QUERY_JOIN_LEFT  2
#define QUERY_JOIN_RIGHT 3

/* Flag bits of the MSysQueries attribute 3 row */
#define QUERY_FLAG_SELECT_STAR  0x01
#define QUERY_FLAG_DISTINCT     0x02	/* for union queries: UNION rather than UNION ALL */
#define QUERY_FLAG_OWNERACCESS  0x04
#define QUERY_FLAG_DISTINCTROW  0x08
#define QUERY_FLAG_TOP          0x10
#define QUERY_FLAG_PERCENT      0x20

/* Flag values of crosstab column and group by rows */
#define QUERY_CROSSTAB_VALUE  0
#define QUERY_CROSSTAB_PIVOT  1
#define QUERY_CROSSTAB_ROW    2

/* A source in the FROM clause: either a table (or saved query), possibly
 * aliased, or a join of two other sources. */
typedef struct QuerySource {
	char *name;	/* name the table is referred to by (its alias, if any); NULL for joins */
	char *sql;	/* table reference as written in the FROM clause */
	struct QuerySource *left;
	struct QuerySource *right;
	int join_type;
	char *on;
	int on_count;
} QuerySource;

typedef struct {
	char *name1;
	char *name2;
	char *expression;
	int flag;
} QueryJoin;

void mdb_list_queries(MdbHandle *mdb, int line_break, char *delimiter);
char * mdb_get_query_id(MdbHandle *mdb,char *query);
static QuerySource *query_source_table(const char *table, const char *alias);
static void query_source_free(gpointer data, gpointer user_data);
static void query_join_free(gpointer data, gpointer user_data);
static char *mdb_build_from_clause(GPtrArray *sources, GPtrArray *joins);
static void mdb_append_parameter(GString *out, const char *name, int type);
static void mdb_append_list_item(GString *list, const char *item);

int main (int argc, char **argv) {
	unsigned int i;
	MdbHandle *mdb = NULL;
	MdbCatalogEntry *entry = NULL, *sys_queries = NULL, *temp = NULL;
	MdbTableDef *table = NULL;
	char *delimiter = NULL;
	int list_only=0;
	int found_match=0;
	int line_break=0;
	int rc=0;
	char *query_id;
	char *query_name = NULL;
    size_t bind_size = QUERY_BIND_SIZE;
	
	// variables for the msysqueries table
	char *attribute = malloc(bind_size);
	char *expression = malloc(bind_size);
	char *flag = malloc(bind_size);
	char *name1 = malloc(bind_size);
	char *name2 = malloc(bind_size);
	char *objectid = malloc(bind_size);
	char *order = malloc(bind_size);
	
	//variables for the generation of sql
	char *sql_tables = NULL;
	GPtrArray *sources = NULL;
	GPtrArray *joins = NULL;
	QueryJoin *join;
	GString *sql_predicate = NULL;
	GString *sql_columns = NULL;
	GString *sql_where = NULL;
	GString *sql_grouping = NULL;
	GString *sql_having = NULL;
	GString *sql_sorting = NULL;
	GString *sql_insert = NULL;
	GString *sql_into = NULL;
	GString *sql_target = NULL;
	GString *sql_target_columns = NULL;
	GString *sql_parameters = NULL;
	GString *xtab_value = NULL, *xtab_rows = NULL, *xtab_pivot = NULL, *xtab_grouping = NULL;
	GPtrArray *union_parts = NULL;
	char *column;
	char *sql_union;
	int select_flags = 0;
	int flagint;
	int query_type = 1;	// 1 select, 2 make-table, 3 append, 4 update, 5 delete, 6 crosstab, 7 DDL, 8 pass-through, 9 union
	char *locale = NULL;
	int print_mdbver = 0;
	
	GError *error = NULL;
	GOptionContext *opt_context;

	GOptionEntry entries[] = {
		{"list", 'L', 0, G_OPTION_ARG_NONE, &list_only, "List queries in the database (default if no query name is passed)", NULL},
		{"newline", '1', 0, G_OPTION_ARG_NONE, &line_break, "Use newline as the delimiter (used in conjunction with listing)", NULL},
		{"delimiter", 'd', 0, G_OPTION_ARG_STRING, &delimiter, "Specify delimiter to use", "delim"},
		{"version", 0, 0, G_OPTION_ARG_NONE, &print_mdbver, "Show mdbtools version and exit", NULL},
		{NULL}
	};
	opt_context = g_option_context_new("<file> <query name> - list or export queries from an Access database");
	g_option_context_add_main_entries(opt_context, entries, NULL /*i18n*/);
	locale = setlocale(LC_CTYPE, "");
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
	/* let's turn list_only on if only a database filename was passed */
	if(argc == 2) {
		list_only=1;
	} else if (argc == 3) {
		query_name= g_locale_to_utf8(argv[2], -1, NULL, NULL, &error);
		if (!query_name) {
			fprintf(stderr, "argument parsing failed: %s\n", error->message);
			exit(1);
		}
	} else {
		fputs("Wrong number of arguments.\n\n", stderr);
		fputs(g_option_context_get_help(opt_context, TRUE, NULL), stderr);
		exit(1);
	}
	setlocale(LC_CTYPE, locale);
	
 	/* open the database */
	if (!(mdb = mdb_open(argv[1],MDB_NOFLAGS))) {
		fprintf(stderr,"Couldn't open database.\n");
		exit(1);
	}

    mdb_set_bind_size(mdb, bind_size);

 	/* read the catalog */
 	if (!mdb_read_catalog (mdb, MDB_ANY)) {
		fprintf(stderr,"File does not appear to be an Access database\n");
		exit(1);
	}
	
	if(list_only) { 
		mdb_list_queries(mdb,line_break,delimiter);
	} else {
		/* let's get the entry for the user specified query
			 we also want to get the catalog for the MSysQueries table
			 while we are here */
		for (i=0; i < mdb->num_catalog; i++) {
			temp = g_ptr_array_index(mdb->catalog, i);
			
			if(temp->object_type == MDB_QUERY && strcmp(temp->object_name,query_name) == 0) {
				entry = g_ptr_array_index(mdb->catalog,i);
				found_match=1;
			} else if(strcmp(temp->object_name,"MSysQueries") == 0) {
				sys_queries = g_ptr_array_index(mdb->catalog,i);
			} 
		}
		
		if(found_match) {
			/* Let's get the id for the query */
			query_id = mdb_get_query_id(mdb,entry->object_name);
			
			table = mdb_read_table(sys_queries);
			if(table && !mdb_read_columns(table)) {
				mdb_free_tabledef(table);
				table = NULL;
			}

			if(table) {

				mdb_bind_column_by_name(table, "Attribute", attribute, NULL);
				mdb_bind_column_by_name(table, "Expression", expression, NULL);
				mdb_bind_column_by_name(table, "Flag", flag, NULL);
				mdb_bind_column_by_name(table, "Name1", name1, NULL);
				mdb_bind_column_by_name(table, "Name2", name2, NULL);
				mdb_bind_column_by_name(table, "ObjectId", objectid, NULL);
				mdb_bind_column_by_name(table, "Order", order, NULL);

				mdb_rewind_table(table);

				sources = g_ptr_array_new();
				joins = g_ptr_array_new();
				sql_predicate = g_string_new("");
				sql_columns = g_string_new("");
				sql_where = g_string_new("");
				sql_grouping = g_string_new("");
				sql_having = g_string_new("");
				sql_sorting = g_string_new("");
				sql_insert = g_string_new("");
				sql_into = g_string_new("");
				sql_target = g_string_new("");
				sql_target_columns = g_string_new("");
				sql_parameters = g_string_new("");
				xtab_value = g_string_new("");
				xtab_rows = g_string_new("");
				xtab_pivot = g_string_new("");
				xtab_grouping = g_string_new("");
				union_parts = g_ptr_array_new();

				while (mdb_fetch_row(table)) {
					if(strcmp(query_id,objectid) == 0) {
						flagint = atoi(flag);
						//we have a row for our query
						switch(atoi(attribute)) {
							case 1:		// query type; Name1 = destination table for make-table/append
								query_type = flagint;
								g_string_assign(sql_target,name1);
								break;
							case 2:		// parameter: Name1 = name, Flag = data type
								mdb_append_parameter(sql_parameters, name1, flagint);
								break;
							case 3:		// predicate; Name1 = TOP value
								select_flags = flagint;
								if (flagint & QUERY_FLAG_DISTINCTROW) {
									g_string_assign(sql_predicate, " DISTINCTROW");
								} else if (flagint & QUERY_FLAG_DISTINCT) {
									g_string_assign(sql_predicate, " DISTINCT");
								}
								if (flagint & (QUERY_FLAG_TOP | QUERY_FLAG_PERCENT)) {
									g_string_append(sql_predicate, " TOP ");
									g_string_append(sql_predicate, name1);
									if (flagint & QUERY_FLAG_PERCENT) {
										g_string_append(sql_predicate, " PERCENT");
									}
								}
								break;
							case 5:		// table name; Name2 = alias
								if(strcmp(name1,"") == 0 && strcmp(expression,"") != 0) {
									// union query: Expression = one of the SELECTs
									g_ptr_array_add(union_parts, g_strdup(expression));
									break;
								}
								g_ptr_array_add(sources, query_source_table(name1, name2));
								break;
							case 6:		// column name
								if(strcmp(name1,"") != 0 && strcmp(name1,expression) != 0) {
									// Name1 = column alias
									column = g_strdup_printf("%s AS [%s]", expression, name1);
								} else {
									column = g_strdup(expression);
								}
								mdb_append_list_item(sql_columns, column);
								// crosstab queries: Flag = role of the column
								if(flagint == QUERY_CROSSTAB_PIVOT) {
									mdb_append_list_item(xtab_pivot, expression);
								} else if(flagint == QUERY_CROSSTAB_ROW) {
									mdb_append_list_item(xtab_rows, column);
								} else {
									mdb_append_list_item(xtab_value, column);
								}
								g_free(column);
								if(strcmp(name2,"") != 0) {
									// Name2 = destination column (append query)
									if(sql_target_columns->len) {
										g_string_append(sql_target_columns,",");
									}
									g_string_append(sql_target_columns,"[");
									g_string_append(sql_target_columns,name2);
									g_string_append(sql_target_columns,"]");
								}
								break;
							case 7:		// join: Name1, Name2 = tables (or aliases), Flag = join type
								join = g_malloc0(sizeof(QueryJoin));
								join->name1 = g_strdup(name1);
								join->name2 = g_strdup(name2);
								join->expression = g_strdup(expression);
								join->flag = flagint;
								g_ptr_array_add(joins, join);
								break;
							case 8:		// where clause
								g_string_assign(sql_where," WHERE ");
								g_string_append(sql_where,expression);
								break;
							case 9:		// group by
								g_string_append(sql_grouping,
									sql_grouping->len ? "," : " GROUP BY ");
								g_string_append(sql_grouping,expression);
								if(flagint != QUERY_CROSSTAB_PIVOT) {
									mdb_append_list_item(xtab_grouping, expression);
								}
								break;
							case 10:		// having clause
								g_string_assign(sql_having," HAVING ");
								g_string_append(sql_having,expression);
								break;
							case 11:		// sorting; Name1 = "D" for descending
								g_string_append(sql_sorting,
									sql_sorting->len ? "," : "ORDER BY ");
								g_string_append(sql_sorting,expression);
								if(strcmp(name1,"D") == 0) {
									g_string_append(sql_sorting," DESC");
								}
								break;
						}
					}
				}
				
				sql_tables = mdb_build_from_clause(sources, joins);
				g_ptr_array_foreach(sources, query_source_free, NULL);
				g_ptr_array_free(sources, TRUE);
				g_ptr_array_foreach(joins, query_join_free, NULL);
				g_ptr_array_free(joins, TRUE);

				/* append (INSERT INTO ... SELECT) and make-table (SELECT ... INTO) queries */
				if(query_type == 3) {
					g_string_append(sql_insert,"INSERT INTO [");
					g_string_append(sql_insert,sql_target->str);
					g_string_append(sql_insert,"] ");
					if(sql_target_columns->len) {
						g_string_append(sql_insert,"(");
						g_string_append(sql_insert,sql_target_columns->str);
						g_string_append(sql_insert,") ");
					}
				} else if(query_type == 2) {
					g_string_append(sql_into," INTO [");
					g_string_append(sql_into,sql_target->str);
					g_string_append(sql_into,"]");
				}

				if(select_flags & QUERY_FLAG_SELECT_STAR) {
					/* "output all fields" */
					GString *all_fields = g_string_new("*");
					if(sql_columns->len) {
						g_string_append(all_fields, ",");
						g_string_append(all_fields, sql_columns->str);
					}
					g_string_free(sql_columns, TRUE);
					sql_columns = all_fields;
				}

				if(sql_parameters->len) {
					fprintf(stdout,"PARAMETERS %s; ",sql_parameters->str);
				}

				/* print out the sql statement */
				if(query_type == 9) {
					/* union query */
					for (i=0; i < union_parts->len; i++) {
						sql_union = g_ptr_array_index(union_parts, i);
						/* drop trailing whitespace */
						while (*sql_union && strchr(" \t\r\n", sql_union[strlen(sql_union)-1]))
							sql_union[strlen(sql_union)-1] = '\0';
						if (i > 0)
							fputs((select_flags & QUERY_FLAG_DISTINCT) ? " UNION " : " UNION ALL ", stdout);
						fputs(sql_union, stdout);
					}
					fprintf(stdout," %s\n",sql_sorting->str);
				} else if(query_type == 6) {
					/* crosstab query */
					fprintf(stdout,"TRANSFORM %s SELECT%s %s FROM %s%s%s%s%s%s%s PIVOT %s\n",
						xtab_value->str,sql_predicate->str,xtab_rows->str,sql_tables,sql_where->str,
						xtab_grouping->len ? " GROUP BY " : "",xtab_grouping->str,
						sql_having->str,sql_sorting->len ? " " : "",sql_sorting->str,xtab_pivot->str);
				} else {
					fprintf(stdout,"%sSELECT%s %s%s FROM %s%s%s%s %s%s\n",sql_insert->str,sql_predicate->str,sql_columns->str,sql_into->str,sql_tables,sql_where->str,sql_grouping->str,sql_having->str,sql_sorting->str,
						(select_flags & QUERY_FLAG_OWNERACCESS) ? " WITH OWNERACCESS OPTION" : "");
				}

				g_string_free(sql_predicate, TRUE);
				g_string_free(sql_columns, TRUE);
				g_string_free(sql_where, TRUE);
				g_string_free(sql_grouping, TRUE);
				g_string_free(sql_having, TRUE);
				g_string_free(sql_sorting, TRUE);
				g_string_free(sql_insert, TRUE);
				g_string_free(sql_into, TRUE);
				g_string_free(sql_target, TRUE);
				g_string_free(sql_target_columns, TRUE);
				g_string_free(sql_parameters, TRUE);
				g_string_free(xtab_value, TRUE);
				g_string_free(xtab_rows, TRUE);
				g_string_free(xtab_pivot, TRUE);
				g_string_free(xtab_grouping, TRUE);
				g_ptr_array_foreach(union_parts, (GFunc)g_free, NULL);
				g_ptr_array_free(union_parts, TRUE);

				g_free(sql_tables);
				mdb_free_tabledef(table);
			} else {
				fprintf(stderr,"Couldn't read the MSysQueries table\n");
				rc = 1;
			}
			free(query_id);
		} else {
			fprintf(stderr,"Couldn't locate the specified query: %s\n",query_name);
			rc = 1;
		}
	}

	mdb_close(mdb);
	g_free(query_name);

	return rc;
}

/**************************************************** 	
		mdb_list_queries
		Description: 	This function prints the list of queries to stdout
		Parameters:	MdbHandle *mdb (handle for the current database)
								int line_break (whether or not to place a line break between each query)
								char *delimiter (delimiter when not using a line break)
		Returns:			nothing
****************************************************/
void mdb_list_queries(MdbHandle *mdb, int line_break, char *delimiter) {
	unsigned int i;
	MdbCatalogEntry *entry;
	
 	/* loop over each entry in the catalog */
 	for (i=0; i < mdb->num_catalog; i++) {
		entry = g_ptr_array_index(mdb->catalog, i);

     	/* if it's a query */
     	if (entry->object_type == MDB_QUERY) {
       		if (line_break) 
				fprintf (stdout, "%s\n", entry->object_name);
			else if (delimiter) 
				fprintf (stdout, "%s%s", entry->object_name, delimiter);
			else 
				fprintf (stdout, "%s ", entry->object_name);
		}
	}
	if (!line_break) 
		fprintf (stdout, "\n");
}

/**************************************************** 	
		mdb_get_query_id
		Description: 	This function returns the id of the passed query
		Parameters:	MdbHandle *mdb (handle for the current database)
								char *query (name of the desired query to retrieve)
		Returns:			char * (id of the current query)
****************************************************/
char * mdb_get_query_id(MdbHandle *mdb, char *query) {
	unsigned int i;
	MdbCatalogEntry *entry = NULL;
	MdbTableDef *table = NULL;
	char *id = malloc(mdb->bind_size);
	char *name = malloc(mdb->bind_size);
	char *type = malloc(mdb->bind_size);
	int found = 0;
	
 	/* loop over each entry in the catalog */
 	for (i=0; i < mdb->num_catalog; i++) {
		entry = g_ptr_array_index(mdb->catalog, i);

		if(strcmp(entry->object_name,"MSysObjects") == 0) {
			break;
		}
	}
	
	table = mdb_read_table(entry);
	if(table && !mdb_read_columns(table)) {
		mdb_free_tabledef(table);
		table = NULL;
	}

	if(table) {

		mdb_bind_column_by_name(table, "Id", id, NULL);
		mdb_bind_column_by_name(table, "Name", name, NULL);
		mdb_bind_column_by_name(table, "Type", type, NULL);

		mdb_rewind_table(table);

		/* forms and reports can have the same name as a query */
		while (mdb_fetch_row(table)) {
			if(strcmp(query,name) == 0 && (atoi(type) & 0x7F) == MDB_QUERY) {
				found = 1;
				break;
			}
		}
		mdb_free_tabledef(table);
	}

	if (!found)
		id[0] = '\0';
	free(name);
	free(type);
	
	return id;
}

/****************************************************
		FROM clause reconstruction

		MSysQueries stores each table of a query in its own row
		(attribute 5, Name2 = alias) and each join in a row (attribute 7)
		naming the two joined tables. Like Access, fold the joins in order
		into the list of tables: the sources containing the two tables of
		a join are replaced by a join of the two, so earlier joins end up
		nested in parentheses, e.g. "(a INNER JOIN b ON ...) INNER JOIN c
		ON ...". Whatever remains in the list is separated by commas.
****************************************************/
static QuerySource *query_source_table(const char *table, const char *alias) {
	QuerySource *source = g_malloc0(sizeof(QuerySource));

	if (alias && alias[0]) {
		source->name = g_strdup(alias);
		source->sql = g_strdup_printf("[%s] AS [%s]", table, alias);
	} else {
		source->name = g_strdup(table);
		source->sql = g_strdup_printf("[%s]", table);
	}
	return source;
}

static void query_source_free(gpointer data, gpointer user_data) {
	QuerySource *source = data;

	if (!source)
		return;
	query_source_free(source->left, NULL);
	query_source_free(source->right, NULL);
	g_free(source->name);
	g_free(source->sql);
	g_free(source->on);
	g_free(source);
}

static void query_join_free(gpointer data, gpointer user_data) {
	QueryJoin *join = data;

	g_free(join->name1);
	g_free(join->name2);
	g_free(join->expression);
	g_free(join);
}

static int query_source_contains(QuerySource *source, const char *name) {
	if (source->name)
		return g_ascii_strcasecmp(source->name, name) == 0;
	return query_source_contains(source->left, name) || query_source_contains(source->right, name);
}

/* Add a join condition; several conditions are written as (a) AND (b) */
static void query_source_add_condition(QuerySource *source, const char *expression) {
	char *on;

	if (source->on_count == 0)
		on = g_strdup(expression);
	else if (source->on_count == 1)
		on = g_strdup_printf("(%s) AND (%s)", source->on, expression);
	else
		on = g_strdup_printf("%s AND (%s)", source->on, expression);
	g_free(source->on);
	source->on = on;
	source->on_count++;
}

static void query_source_append_sql(GString *out, QuerySource *source, int nested) {
	const char *join_type;

	if (source->name) {
		g_string_append(out, source->sql);
		return;
	}
	switch (source->join_type) {
		case QUERY_JOIN_LEFT:
			join_type = " LEFT JOIN ";
			break;
		case QUERY_JOIN_RIGHT:
			join_type = " RIGHT JOIN ";
			break;
		default:
			join_type = " INNER JOIN ";
			break;
	}
	if (nested)
		g_string_append(out, "(");
	query_source_append_sql(out, source->left, 1);
	g_string_append(out, join_type);
	query_source_append_sql(out, source->right, 1);
	g_string_append(out, " ON ");
	g_string_append(out, source->on);
	if (nested)
		g_string_append(out, ")");
}

static char *mdb_build_from_clause(GPtrArray *sources, GPtrArray *joins) {
	QuerySource *from, *to, *source;
	QueryJoin *join;
	GString *out;
	unsigned int i, j;

	for (j=0; j < joins->len; j++) {
		join = g_ptr_array_index(joins, j);
		from = to = NULL;
		for (i=0; i < sources->len && (!from || !to); i++) {
			source = g_ptr_array_index(sources, i);
			if (!from && query_source_contains(source, join->name1)) {
				from = source;
				if (!to && query_source_contains(source, join->name2))
					to = source;
			} else if (!to && query_source_contains(source, join->name2)) {
				to = source;
			}
		}
		if (from && from == to) {
			/* the tables are already joined: another condition of that join */
			if (!from->name)
				query_source_add_condition(from, join->expression);
			continue;
		}
		if (from)
			g_ptr_array_remove(sources, from);
		else
			from = query_source_table(join->name1, NULL);
		if (to)
			g_ptr_array_remove(sources, to);
		else
			to = query_source_table(join->name2, NULL);

		source = g_malloc0(sizeof(QuerySource));
		source->left = from;
		source->right = to;
		source->join_type = join->flag;
		query_source_add_condition(source, join->expression);
		g_ptr_array_add(sources, source);
	}

	out = g_string_new("");
	for (i=0; i < sources->len; i++) {
		if (i > 0)
			g_string_append(out, ",");
		query_source_append_sql(out, g_ptr_array_index(sources, i), 0);
	}
	return g_string_free(out, FALSE);
}

static void mdb_append_list_item(GString *list, const char *item) {
	if (list->len)
		g_string_append(list, ",");
	g_string_append(list, item);
}

/* Append a "[name] type" entry of a PARAMETERS declaration. The type is the
 * column type code (MDB_BOOL...MDB_NUMERIC) of the parameter. */
static void mdb_append_parameter(GString *out, const char *name, int type) {
	const char *type_name;
	char **parts;
	int i;

	switch (type) {
		case MDB_BOOL: type_name = "Bit"; break;
		case MDB_BYTE: type_name = "Byte"; break;
		case MDB_INT: type_name = "Short"; break;
		case MDB_LONGINT: type_name = "Long"; break;
		case MDB_MONEY: type_name = "Currency"; break;
		case MDB_FLOAT: type_name = "IEEESingle"; break;
		case MDB_DOUBLE: type_name = "IEEEDouble"; break;
		case MDB_DATETIME: type_name = "DateTime"; break;
		case MDB_BINARY: type_name = "Binary"; break;
		case MDB_TEXT: type_name = "Text"; break;
		case MDB_OLE: type_name = "LongBinary"; break;
		case MDB_MEMO: type_name = "LongText"; break;
		case MDB_REPID: type_name = "Guid"; break;
		case MDB_NUMERIC: type_name = "Decimal"; break;
		default: type_name = "Value"; break;
	}

	if (out->len)
		g_string_append(out, ",");
	if (strchr(name, '[')) {
		/* already quoted */
		g_string_append(out, name);
	} else {
		/* Forms!Form Name!Control -> [Forms]![Form Name]![Control] */
		parts = g_strsplit(name, "!", -1);
		for (i=0; parts[i]; i++) {
			if (i > 0)
				g_string_append(out, "!");
			g_string_append(out, "[");
			g_string_append(out, parts[i]);
			g_string_append(out, "]");
		}
		g_strfreev(parts);
	}
	g_string_append(out, " ");
	g_string_append(out, type_name);
}
