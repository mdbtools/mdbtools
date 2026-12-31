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

#include <time.h>
#include <inttypes.h>
#include "mdbprivate.h"

//static int mdb_copy_index_pg(MdbTableDef *table, MdbIndex *idx, MdbIndexPage *ipg);
static int mdb_add_row_to_leaf_pg(MdbTableDef *table, MdbIndex *idx, MdbIndexPage *ipg, MdbField *idx_fields, guint32 pgnum, guint16 rownum);

void
mdb_put_int16(void *buf, guint32 offset, guint32 value)
{
    unsigned char *u8_buf = (unsigned char *)buf + offset;
    u8_buf[0] = (value & 0xFF);
    u8_buf[1] = (value >> 8) & 0xFF;
}
void
_mdb_put_int16(void *buf, guint32 offset, guint32 value)
#ifdef HAVE_ATTRIBUTE_ALIAS
__attribute__((alias("mdb_put_int16")));
#else
{ mdb_put_int16(buf, offset, value); }
#endif

void
mdb_put_int32(void *buf, guint32 offset, guint32 value)
{
    unsigned char *u8_buf = (unsigned char *)buf + offset;
    u8_buf[0] = (value & 0xFF);
    u8_buf[1] = (value >> 8) & 0xFF;
    u8_buf[2] = (value >> 16) & 0xFF;
    u8_buf[3] = (value >> 24) & 0xFF;
}
void
_mdb_put_int32(void *buf, guint32 offset, guint32 value)
#ifdef HAVE_ATTRIBUTE_ALIAS
__attribute__((alias("mdb_put_int32")));
#else
{ mdb_put_int32(buf, offset, value); }
#endif

void
mdb_put_int32_msb(void *buf, guint32 offset, guint32 value)
{
    unsigned char *u8_buf = (unsigned char *)buf + offset;
    u8_buf[3] = (value & 0xFF);
    u8_buf[2] = (value >> 8) & 0xFF;
    u8_buf[1] = (value >> 16) & 0xFF;
    u8_buf[0] = (value >> 24) & 0xFF;
}
void
_mdb_put_int32_mdb(void *buf, guint32 offset, guint32 value)
#ifdef HAVE_ATTRIBUTE_ALIAS
__attribute__((alias("mdb_put_int32_msb")));
#else
{ mdb_put_int32_msb(buf, offset, value); }
#endif

ssize_t
mdb_write_pg(MdbHandle *mdb, unsigned long pg)
{
	ssize_t len;
	off_t offset = pg * mdb->fmt->pg_size;
	unsigned char *buf = mdb->pg_buf;

    fseeko(mdb->f->stream, 0, SEEK_END);
	/* is page beyond current size + 1 ? */
	if (ftello(mdb->f->stream) < offset + mdb->fmt->pg_size) {
		fprintf(stderr,"offset %" PRIu64 " is beyond EOF\n",(uint64_t)offset);
		return 0;
	}
	fseeko(mdb->f->stream, offset, SEEK_SET);

	if (pg != 0 && mdb->f->db_key != 0)
	{
		buf = g_memdup2(mdb->pg_buf, mdb->fmt->pg_size);
		unsigned int tmp_key = mdb->f->db_key ^ pg;
		mdbi_rc4((unsigned char*)&tmp_key, 4, buf, mdb->fmt->pg_size);
	}

	len = fwrite(buf, 1, mdb->fmt->pg_size, mdb->f->stream);

	if (buf != mdb->pg_buf) {
		g_free(buf);
	}

	if (ferror(mdb->f->stream)) {
		perror("write");
		return 0;
	} else if (len<mdb->fmt->pg_size) {
	/* fprintf(stderr,"EOF reached %d bytes returned.\n",len, mdb->pg_size); */
		return 0;
	}
	mdb->cur_pos = 0;
	return len;
}

static int 
mdb_is_col_indexed(MdbTableDef *table, int colnum)
{
	unsigned int i, j;
	MdbIndex *idx;

	for (i=0;i<table->num_idxs;i++) {
		idx = g_ptr_array_index (table->indices, i);
		for (j=0;j<idx->num_keys;j++) {
			if (idx->key_col_num[j]==colnum) return 1;
		}
	}
	return 0;
}

static int
mdb_crack_row4(MdbHandle *mdb, unsigned int row_start, unsigned int row_end,
        unsigned int bitmask_sz, unsigned int row_var_cols, unsigned int *var_col_offsets)
{
	unsigned int i;

	/* column count, offsets and end of data, number of offsets, null mask */
	if (2 + (row_var_cols+1)*2 + 2 + bitmask_sz > row_end - row_start + 1)
		return 0;

	for (i=0; i<row_var_cols+1; i++) {
		var_col_offsets[i] = mdb_get_int16(mdb->pg_buf,
			row_end - bitmask_sz - 3 - (i*2));
	}

    return 1;
}
static int
mdb_crack_row3(MdbHandle *mdb, unsigned int row_start, unsigned int row_end,
        unsigned int bitmask_sz, unsigned int row_var_cols, unsigned int *var_col_offsets)
{
	unsigned int i;
	unsigned int num_jumps = 0, jumps_used = 0;
	unsigned int col_ptr, row_len;

	row_len = row_end - row_start + 1;
	num_jumps = (row_len - 1) / 256;

	/* column count, offsets and end of data, jump table, number of
	 * offsets, null mask */
	if (1 + (row_var_cols+1) + num_jumps + 1 + bitmask_sz > row_len)
		return 0;

	col_ptr = row_end - bitmask_sz - num_jumps - 1;
	/* If last jump is a dummy value, ignore it */
	if ((col_ptr-row_start-row_var_cols)/256 < num_jumps)
		num_jumps--;

	jumps_used = 0;
	for (i=0; i<row_var_cols+1; i++) {
		while ((jumps_used < num_jumps)
		 && (i == mdb->pg_buf[row_end-bitmask_sz-jumps_used-1])) {
			jumps_used++;
		}
		var_col_offsets[i] = mdb->pg_buf[col_ptr-i]+(jumps_used*256);
	}

    return 1;
}
/**
 * @brief Cracks a row buffer apart into its component fields.
 * @param table: Table that the row belongs to
 * @param row_start: offset to start of row on current page
 * @param row_size: size of the row in bytes
 * @param fields: pointer to MdbField array to be populated by mdb_crack_row
 *
 *
 * A row buffer is that portion of a data page which contains the values for
 * that row.  Its beginning and end can be found in the row offset table.
 *
 * The resulting MdbField array contains pointers into the row for each field 
 * present.  Be aware that by modifying field[]->value, you would be modifying 
 * the row buffer itself, not a copy.
 *
 * This routine is mostly used internally by mdb_fetch_row() but may have some
 * applicability for advanced application programs.
 *
 * @return: number of fields present, or -1 if the buffer is invalid.
 */
int
mdb_crack_row(MdbTableDef *table, int row_start, size_t row_size, MdbField *fields)
{
	MdbColumn *col;
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;
	void *pg_buf = mdb->pg_buf;
	unsigned int row_var_cols=0, row_cols;
	unsigned char *nullmask;
	unsigned int bitmask_sz;
	unsigned int *var_col_offsets = NULL;
	unsigned int fixed_cols_found, row_fixed_cols;
	unsigned int col_count_size;
	unsigned int i;
	unsigned int row_end;

	/* The sizes and offsets below come from the file. Check them against
	 * the row, not just the page, or a corrupt row is decoded from the
	 * bytes of its neighbours. */
	col_count_size = IS_JET3(mdb) ? 1 : 2;
	if (row_start < 0 || row_start > mdb->fmt->pg_size ||
			row_size < col_count_size ||
			row_size > (size_t)mdb->fmt->pg_size - row_start) {
		fprintf(stderr, "warning: Invalid page buffer detected in mdb_crack_row.\n");
		return -1;
	}
	row_end = (unsigned int)row_start + (unsigned int)row_size - 1;

	if (mdb_get_option(MDB_DEBUG_ROW)) {
		mdb_buffer_dump(pg_buf, row_start, row_size);
	}

	row_cols = IS_JET3(mdb) ? mdb_get_byte(pg_buf, row_start) :
		mdb_get_int16(pg_buf, row_start);

	bitmask_sz = (row_cols + 7) / 8;
    if (col_count_size + bitmask_sz > row_size) {
        fprintf(stderr, "warning: Invalid page buffer detected in mdb_crack_row.\n");
        return -1;
    }

	nullmask = (unsigned char*)pg_buf + row_end - bitmask_sz + 1;

	/* read table of variable column locations. Their number is as wide as
	 * the column count; a row without room for it has none. */
	if (table->num_var_cols > 0 && 2*col_count_size + bitmask_sz <= row_size) {
		row_var_cols = IS_JET3(mdb) ?
			mdb_get_byte(pg_buf, row_end - bitmask_sz) :
			mdb_get_int16(pg_buf, row_end - bitmask_sz - 1);
	}
	if (row_var_cols > 0) {
		var_col_offsets = g_malloc((row_var_cols+1)*sizeof(int));
        int success = 0;
		if (IS_JET3(mdb)) {
			success = mdb_crack_row3(mdb, row_start, row_end, bitmask_sz,
                    row_var_cols, var_col_offsets);
		} else {
			success = mdb_crack_row4(mdb, row_start, row_end, bitmask_sz,
                    row_var_cols, var_col_offsets);
		}
        if (!success) {
            fprintf(stderr, "warning: Invalid page buffer detected in mdb_crack_row.\n");
            g_free(var_col_offsets);
            return -1;
        }
	}

	if (row_var_cols > row_cols) {
		fprintf(stderr, "warning: Invalid page buffer detected in mdb_crack_row.\n");
		g_free(var_col_offsets);
		return -1;
	}

	fixed_cols_found = 0;
	row_fixed_cols = row_cols - row_var_cols;

	if (mdb_get_option(MDB_DEBUG_ROW)) {
		fprintf(stdout,"bitmask_sz %d\n", bitmask_sz);
		fprintf(stdout,"row_var_cols %d\n", row_var_cols);
		fprintf(stdout,"row_fixed_cols %d\n", row_fixed_cols);
	}

	for (i=0;i<table->num_cols;i++) {
		unsigned int byte_num, bit_num;
		unsigned int col_start;
		col = g_ptr_array_index(table->columns,i);
		fields[i].colnum = i;
		fields[i].is_fixed = col->is_fixed;
		byte_num = col->col_num / 8;
		bit_num = col->col_num % 8;
		/* col_num comes from the table definition and may point
		 * past the nullmask this row actually carries (which is
		 * sized by row_cols, e.g. a column added after this row
		 * was written, or a corrupt definition); reading it
		 * would read past the row, and past the page buffer
		 * for a row at the end of a page. Such a column is
		 * absent from the row, so treat it as NULL. */
		if (col->col_num < 0 || byte_num >= bitmask_sz) {
			fields[i].start = 0;
			fields[i].value = NULL;
			fields[i].siz = 0;
			fields[i].is_null = 1;
			continue;
		}
		/* logic on nulls is reverse, 1 is not null, 0 is null */
		fields[i].is_null = nullmask[byte_num] & (1 << bit_num) ? 0 : 1;

		if ((fields[i].is_fixed)
		 && (fixed_cols_found < row_fixed_cols)) {
			col_start = col->fixed_offset + col_count_size;
			fields[i].start = row_start + col_start;
			fields[i].value = (char*)pg_buf + row_start + col_start;
			fields[i].siz = col->col_size;
			fixed_cols_found++;
		/* Use col->var_col_num because a deleted column is still
		 * present in the variable column offsets table for the row */
		} else if ((!fields[i].is_fixed)
		 && (col->var_col_num < row_var_cols)) {
			col_start = var_col_offsets[col->var_col_num];
			fields[i].start = row_start + col_start;
			fields[i].value = (char*)pg_buf + row_start + col_start;
			fields[i].siz = var_col_offsets[(col->var_col_num)+1] -
		                col_start;
		} else {
			fields[i].start = 0;
			fields[i].value = NULL;
			fields[i].siz = 0;
			fields[i].is_null = 1;
		}
		if (fields[i].siz < 0 ||
		    (size_t)(fields[i].start + fields[i].siz) > row_start + row_size) {
			fprintf(stderr, "warning: Invalid data location detected in mdb_crack_row. Table:%s Column:%i\n",table->name, i);
			g_free(var_col_offsets);
			return -1;
		}
	}

	g_free(var_col_offsets);
	return row_cols;
}

static int
mdb_pack_null_mask(unsigned char *buffer, int num_fields, MdbField *fields)
{
	int pos = 0, bit = 0, byte = 0;
	int i;

	/* 'Not null' bitmap */
	for (i=0; i<num_fields; i++) {
		/* column is null if bit is clear (0) */
		if (!fields[i].is_null) {
			byte |= 1 << bit;
			//printf("%d %d %d %d\n", i, bit, 1 << bit, byte);
		}
		bit++;
		if (bit==8) {
			buffer[pos++] = byte;
			bit = byte = 0;
		}
	}
	/* if we've written any bits to the current byte, flush it */
	if (bit)
		buffer[pos++] = byte;
	
	return pos;
}
/* fields must be ordered with fixed columns first, then vars, subsorted by 
 * column number */
static int
mdb_pack_row4(MdbTableDef *table, unsigned char *row_buffer, unsigned int num_fields, MdbField *fields)
{
	unsigned int pos = 0;
	unsigned int var_cols = 0;
	unsigned int i;

	row_buffer[pos++] = num_fields & 0xff;
	row_buffer[pos++] = (num_fields >> 8) & 0xff; 

	/* Fixed length columns */
	for (i=0;i<num_fields;i++) {
		if (fields[i].is_fixed) {
			fields[i].offset = pos;
			if (!fields[i].is_null && fields[i].siz > 0) {
				memcpy(&row_buffer[pos], fields[i].value, fields[i].siz);
			} else if (fields[i].siz > 0) {
				/* don't store what the caller's buffer contained */
				memset(&row_buffer[pos], 0, fields[i].siz);
			}
			pos += fields[i].siz;
		}
	}
	/* For tables without variable-length columns */
	if (table->num_var_cols == 0) {
		pos += mdb_pack_null_mask(&row_buffer[pos], num_fields, fields);
		return pos;
	}
	/* Variable length columns */
	for (i=0;i<num_fields;i++) {
		if (!fields[i].is_fixed) {
			var_cols++;
			fields[i].offset = pos;
			if (! fields[i].is_null && fields[i].siz > 0) {
				memcpy(&row_buffer[pos], fields[i].value, fields[i].siz);
				pos += fields[i].siz;
			}
		}
	}
	/* EOD */
	row_buffer[pos] = pos & 0xff;
	row_buffer[pos+1] = (pos >> 8) & 0xff;
	pos += 2;

	/* Offsets of the variable-length columns */
	for (i=num_fields; i>0; i--) {
		if (!fields[i-1].is_fixed) {
			row_buffer[pos++] = fields[i-1].offset & 0xff;
			row_buffer[pos++] = (fields[i-1].offset >> 8) & 0xff;
		}
	}
	/* Number of variable-length columns */
	row_buffer[pos++] = var_cols & 0xff;
	row_buffer[pos++] = (var_cols >> 8) & 0xff;

	pos += mdb_pack_null_mask(&row_buffer[pos], num_fields, fields);
	return pos;
}

static int
mdb_pack_row3(MdbTableDef *table, unsigned char *row_buffer, unsigned int num_fields, MdbField *fields)
{
	unsigned int pos = 0;
	unsigned int var_cols = 0;
	unsigned int i, j;
	unsigned char *offset_high;

	row_buffer[pos++] = num_fields;

	/* Fixed length columns */
	for (i=0;i<num_fields;i++) {
		if (fields[i].is_fixed) {
			fields[i].offset = pos;
			if (!fields[i].is_null && fields[i].siz > 0) {
				memcpy(&row_buffer[pos], fields[i].value, fields[i].siz);
			} else if (fields[i].siz > 0) {
				/* don't store what the caller's buffer contained */
				memset(&row_buffer[pos], 0, fields[i].siz);
			}
			pos += fields[i].siz;
		}
	}
	/* For tables without variable-length columns */
	if (table->num_var_cols == 0) {
		pos += mdb_pack_null_mask(&row_buffer[pos], num_fields, fields);
		return pos;
	}
	/* Variable length columns */
	for (i=0;i<num_fields;i++) {
		if (!fields[i].is_fixed) {
			var_cols++;
			fields[i].offset = pos;
			if (! fields[i].is_null && fields[i].siz > 0) {
				memcpy(&row_buffer[pos], fields[i].value, fields[i].siz);
				pos += fields[i].siz;
			}
		}
	}

	offset_high = g_malloc(var_cols+1);
	offset_high[0] = (pos >> 8) & 0xff;
	j = 1;
	
	/* EOD */
	row_buffer[pos] = pos & 0xff;
	pos++;

	/* Variable length column offsets */
	for (i=num_fields; i>0; i--) {
		if (!fields[i-1].is_fixed) {
			row_buffer[pos++] = fields[i-1].offset & 0xff;
			offset_high[j++] = (fields[i-1].offset >> 8) & 0xff;
		}
	}

	/* Dummy jump table entry */
	if (offset_high[0] < (pos+(num_fields+7)/8-1)/255) {
		row_buffer[pos++] = 0xff;
	}
	/* Jump table */
	for (i=0; i<var_cols; i++) {
		if (offset_high[i] > offset_high[i+1]) {
			row_buffer[pos++] = var_cols-i;
		}
	}
	g_free(offset_high);

	row_buffer[pos++] = var_cols;

	pos += mdb_pack_null_mask(&row_buffer[pos], num_fields, fields);
	return pos;
}
int
mdb_pack_row(MdbTableDef *table, unsigned char *row_buffer, int unsigned num_fields, MdbField *fields)
{
	MdbHandle *mdb = table->entry->mdb;
	size_t max_size = (size_t)mdb->fmt->pg_size;

	if (max_size > MDB_PGSIZE)
		max_size = MDB_PGSIZE;
	/* Jet3 encodes num_fields and var_cols in single bytes */
	if (IS_JET3(mdb) && num_fields > 255)
		return -1;
	if (table->is_temp_table) {
		unsigned int i;
		if (num_fields > table->num_cols)
			return -1;
		for (i=0; i<num_fields; i++) {
			MdbColumn *c = g_ptr_array_index(table->columns, i);
			fields[i].is_null = (fields[i].value) ? 0 : 1;
			fields[i].colnum = i;
			fields[i].is_fixed = c->is_fixed;
			if ((c->col_type != MDB_TEXT)
			 && (c->col_type != MDB_MEMO)) {
				fields[i].siz = c->col_size;
			}
		}
	}
	/* Compute an upper bound on the packed size against the page size
	 * (including temp-table sizes set above) before writing to row_buffer. */
	{
		unsigned int i;
		size_t total;
		if (num_fields > max_size)
			return -1;
		total = 2 + (num_fields + 7) / 8;
		for (i = 0; i < num_fields; i++) {
			if (fields[i].siz < 0)
				return -1;
			if (!fields[i].is_null && fields[i].siz > 0 && !fields[i].value)
				return -1;
			if (fields[i].is_fixed || !fields[i].is_null)
				total += (size_t)fields[i].siz;
			if (!fields[i].is_fixed)
				total += 2; /* var column offset (and worst-case jump) */
			if (total > max_size)
				return -1;
		}
		if (total + 4 > max_size)
			return -1;
	}
	if (IS_JET3(mdb)) {
		return mdb_pack_row3(table, row_buffer, num_fields, fields);
	} else {
		return mdb_pack_row4(table, row_buffer, num_fields, fields);
	}
}
int
mdb_pg_get_freespace(MdbHandle *mdb)
{
	int rows, free_start, free_end;
	int row_count_offset = mdb->fmt->row_count_offset;

	rows = mdb_get_int16(mdb->pg_buf, row_count_offset);
	free_start = row_count_offset + 2 + (rows * 2);
	/* the row count comes from the file; a corrupt one would put the row
	 * offset table past the end of the page buffer */
	if (free_start > mdb->fmt->pg_size) {
		fprintf(stderr, "warning: invalid row count %d on page\n", rows);
		return 0;
	}
	free_end = mdb_get_int16(mdb->pg_buf, row_count_offset + (rows * 2)) & OFFSET_MASK;
	/* callers compare against and add to unsigned sizes, so never report
	 * a negative amount of space */
	if (free_end < free_start)
		free_end = free_start;
	mdb_debug(MDB_DEBUG_WRITE,"free space left on page = %d", free_end - free_start);
	return (free_end - free_start);
}
void *
mdb_new_leaf_pg(MdbCatalogEntry *entry)
{
	MdbHandle *mdb = entry->mdb;
	void *new_pg = g_malloc0(mdb->fmt->pg_size);
		
	mdb_put_int16(new_pg, 0, 0x0104);
	mdb_put_int32(new_pg, 4, entry->table_pg);
	
	return new_pg;
}
void *
mdb_new_data_pg(MdbCatalogEntry *entry)
{
	MdbFormatConstants *fmt = entry->mdb->fmt;
	void *new_pg = g_malloc0(fmt->pg_size);
		
	mdb_put_int16(new_pg, 0, 0x0101);
	mdb_put_int16(new_pg, 2, fmt->pg_size - fmt->row_count_offset - 2);
	mdb_put_int32(new_pg, 4, entry->table_pg);
	
	return new_pg;
}

/* could be static */
int
mdb_update_indexes(MdbTableDef *table, int num_fields, MdbField *fields, guint32 pgnum, guint16 rownum)
{
	unsigned int i;
	MdbIndex *idx;
	
	for (i=0;i<table->num_idxs;i++) {
		idx = g_ptr_array_index (table->indices, i);
		mdb_debug(MDB_DEBUG_WRITE,"Updating %s (%d).", idx->name, idx->index_type);
		if (idx->index_type==1) {
			mdb_update_index(table, idx, num_fields, fields, pgnum, rownum);
		}
	}
	return 1;
}

int
mdb_init_index_chain(MdbTableDef *table, MdbIndex *idx)
{
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;

	table->scan_idx = idx;
	table->chain = g_malloc0(sizeof(MdbIndexChain));
	table->mdbidx = mdb_clone_handle(mdb);
	mdb_read_pg(table->mdbidx, table->scan_idx->first_pg);

	return 1;
}

/* could be static */
int
mdb_update_index(MdbTableDef *table, MdbIndex *idx, unsigned int num_fields, MdbField *fields, guint32 pgnum, guint16 rownum)
{
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;
	/*int idx_xref[16];*/
	unsigned int i, j;
	MdbIndexChain *chain;
	MdbField idx_fields[10];

	memset(idx_fields, 0, sizeof(idx_fields));
	for (i = 0; i < idx->num_keys; i++) {
		for (j = 0; j < num_fields; j++) {
			// key_col_num is 1 based, can't remember why though
			if (fields[j].colnum == idx->key_col_num[i]-1) {
				/* idx_xref[i] = j; */
				idx_fields[i] = fields[j];
			}
		}
	}
/*
	for (i = 0; i < idx->num_keys; i++) {
		fprintf(stdout, "key col %d (%d) is mapped to field %d (%d %d)\n",
			i, idx->key_col_num[i], idx_xref[i], fields[idx_xref[i]].colnum, 
			fields[idx_xref[i]].siz);
	}
	for (i = 0; i < num_fields; i++) {
		fprintf(stdout, "%d (%d %d)\n",
			i, fields[i].colnum, 
			fields[i].siz);
	}
*/

	chain = g_malloc0(sizeof(MdbIndexChain));

	if (!mdb_index_find_row(mdb, idx, chain, pgnum, rownum) ||
		chain->cur_depth < 1 || chain->cur_depth > MDB_MAX_INDEX_DEPTH) {
		g_free(chain);
		return 0;
	}
	//printf("chain depth = %d\n", chain->cur_depth);
	//printf("pg = %" G_GUINT32_FORMAT "\n",
		//chain->pages[chain->cur_depth-1].pg);
	//mdb_copy_index_pg(table, idx, &chain->pages[chain->cur_depth-1]);
	mdb_add_row_to_leaf_pg(table, idx, &chain->pages[chain->cur_depth-1], idx_fields, pgnum, rownum);
	g_free(chain);
	return 1;
}

int
mdb_insert_row(MdbTableDef *table, int num_fields, MdbField *fields)
{
	int new_row_size;
	unsigned char row_buffer[4096];
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;
	MdbFormatConstants *fmt = mdb->fmt;
	gint32 pgnum;
	guint16 rownum;

	if (!mdb->f->writable) {
		fprintf(stderr, "File is not open for writing\n");
		return 0;
	}
	new_row_size = mdb_pack_row(table, row_buffer, num_fields, fields);
	if (new_row_size < 0) {
		fprintf(stderr, "Row is too large to fit on a page\n");
		return 0;
	}
	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(row_buffer, 0, new_row_size);
	}
	pgnum = mdb_map_find_next_freepage(table, new_row_size);
	if (!pgnum || pgnum == -1) {
		fprintf(stderr, "Unable to allocate new page.\n");
		return 0;
	}

	rownum = mdb_add_row_to_pg(table, row_buffer, new_row_size);
	if (!rownum)
		return 0;

	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(mdb->pg_buf, 0, 40);
		mdb_buffer_dump(mdb->pg_buf, fmt->pg_size - 160, 160);
	}
	mdb_debug(MDB_DEBUG_WRITE, "writing page %d", pgnum);
	if (!mdb_write_pg(mdb, pgnum)) {
		fprintf(stderr, "write failed!\n");
		return 0;
	}

	mdb_update_indexes(table, num_fields, fields, pgnum, rownum);
 
	return 1;
}
/*
 * Assumes caller has verfied space is available on page and adds the new 
 * row to the current pg_buf.
 */
guint16
mdb_add_row_to_pg(MdbTableDef *table, unsigned char *row_buffer, int new_row_size)
{
	void *new_pg;
	int num_rows, i, pos, row_start;
	size_t row_size;
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;
	MdbFormatConstants *fmt = mdb->fmt;

	if (new_row_size < 0 || new_row_size > fmt->pg_size)
		return 0;
	if (table->is_temp_table) {
		GPtrArray *pages = table->temp_table_pages;
		if (pages->len == 0) {
			new_pg = mdb_new_data_pg(entry);
			g_ptr_array_add(pages, new_pg);
		} else {
			new_pg = g_ptr_array_index(pages, pages->len - 1);
			if (mdb_get_int16(new_pg, 2) < new_row_size + 2) {
				new_pg = mdb_new_data_pg(entry);
				g_ptr_array_add(pages, new_pg);
			}
		}

		num_rows = mdb_get_int16(new_pg, fmt->row_count_offset);
		pos = (num_rows == 0) ? fmt->pg_size :
			mdb_get_int16(new_pg, fmt->row_count_offset + (num_rows*2));
	} else {  /* is not a temp table */
		new_pg = mdb_new_data_pg(entry);

		num_rows = mdb_get_int16(mdb->pg_buf, fmt->row_count_offset);
		pos = fmt->pg_size;

		/* copy existing rows, keeping their deleted/lookup flags */
		for (i=0;i<num_rows;i++) {
			if (mdb_find_row(mdb, i, &row_start, &row_size)) {
				fprintf(stderr, "mdb_add_row_to_pg: invalid row %d on page\n", i);
				g_free(new_pg);
				return 0;
			}
			/* Row sizes telescope only while offsets descend; a
			 * corrupt offset table can make the rebuilt page
			 * overflow its header, so bound pos before copying. */
			if (pos < fmt->row_count_offset + 2 + (num_rows + 1) * 2 ||
			    row_size > (size_t)(pos - (fmt->row_count_offset + 2 + (num_rows + 1) * 2))) {
				fprintf(stderr, "mdb_add_row_to_pg: rows do not fit on page\n");
				g_free(new_pg);
				return 0;
			}
			pos -= row_size;
			memcpy((char*)new_pg + pos, mdb->pg_buf + (row_start & OFFSET_MASK), row_size);
			mdb_put_int16(new_pg, (fmt->row_count_offset + 2) + (i*2), pos | (row_start & ~OFFSET_MASK));
		}
	}

	/* add our new row */
	if (pos < fmt->row_count_offset + 2 + (num_rows + 1) * 2 ||
	    new_row_size > pos - (fmt->row_count_offset + 2 + (num_rows + 1) * 2)) {
		if (!table->is_temp_table)
			g_free(new_pg);
		return 0;
	}
	pos -= new_row_size;
	memcpy((char*)new_pg + pos, row_buffer, new_row_size);
	/* add row to the row offset table */
	mdb_put_int16(new_pg, (fmt->row_count_offset + 2) + (num_rows*2), pos);

	/* update number rows on this page */
	num_rows++;
	mdb_put_int16(new_pg, fmt->row_count_offset, num_rows);

	/* update the freespace */
	mdb_put_int16(new_pg,2,pos - fmt->row_count_offset - 2 - (num_rows*2));

	/* copy new page over old */
	if (!table->is_temp_table) {
		memcpy(mdb->pg_buf, new_pg, fmt->pg_size);
		g_free(new_pg);
	}

	return num_rows;
}
int 
mdb_update_row(MdbTableDef *table)
{
    int row_start, row_end;
    unsigned int i;
    MdbColumn *col;
    MdbCatalogEntry *entry = table->entry;
    MdbHandle *mdb = entry->mdb;
    MdbField *fields;
    unsigned char row_buffer[4096];
	size_t old_row_size;
	int new_row_size;
    int num_fields;

	if (!mdb->f->writable) {
		fprintf(stderr, "File is not open for writing\n");
		return 0;
	}
	if (table->cur_phys_pg && mdb->cur_pg != table->cur_phys_pg) {
		/* the row was reached through an overflow pointer, so the page
		 * buffer does not hold the table's data page */
		fprintf(stderr, "Updating a row stored on an overflow page is not supported\n");
		return 0;
	}
	if (mdb_find_row(mdb, table->cur_row-1, &row_start, &old_row_size)) {
		fprintf(stderr, "Invalid row, update will not occur\n");
		return 0;
	}
	row_end = row_start + old_row_size - 1;

	row_start &= 0x0FFF; /* remove flags */

	mdb_debug(MDB_DEBUG_WRITE,"page %lu row %d start %d end %d", (unsigned long) table->cur_phys_pg, table->cur_row-1, row_start, row_end);
	if (mdb_get_option(MDB_DEBUG_LIKE))
		mdb_buffer_dump(mdb->pg_buf, row_start, old_row_size);

	for (i=0;i<table->num_cols;i++) {
		col = g_ptr_array_index(table->columns,i);
		if (col->bind_ptr && mdb_is_col_indexed(table,i)) {
			fprintf(stderr, "Attempting to update column that is part of an index\n");
			return 0;
		}
	}
	/* num_cols comes from the table definition and is not capped
	 * at the 255 columns Access itself allows */
	fields = g_malloc0(sizeof(MdbField) * (table->num_cols ? table->num_cols : 1));
	num_fields = mdb_crack_row(table, row_start, old_row_size, fields);
    if (num_fields == -1) {
		fprintf(stderr, "Invalid row buffer, update will not occur\n");
		g_free(fields);
        return 0;
    }
	/* mdb_crack_row() returns the row's own column count, which can
	 * exceed the table definition on a corrupt row header; fields
	 * holds only table->num_cols entries */
	if (num_fields > (int)table->num_cols)
		num_fields = (int)table->num_cols;

	if (mdb_get_option(MDB_DEBUG_WRITE)) {
        /*
		for (i=0;i<num_fields;i++) {
			printf("col %d %d start %d siz %d fixed 5d\n", i, fields[i].colnum, fields[i].start, fields[i].siz, fields[i].is_fixed);
		} */
	}
	for (i=0;i<table->num_cols;i++) {
		col = g_ptr_array_index(table->columns,i);
		if (col->bind_ptr) {
			if (!col->len_ptr) {
				fprintf(stderr, "Column %s has no bound length, update will not occur\n", col->name);
				g_free(fields);
				return 0;
			}
			fields[i].value = col->bind_ptr;
			fields[i].siz = *(col->len_ptr);
		}
	}

	new_row_size = mdb_pack_row(table, row_buffer, num_fields, fields);
	g_free(fields);
	if (new_row_size < 0) {
		fprintf(stderr, "Row is too large to fit on a page, update will not occur\n");
		return 0;
	}
	if (mdb_get_option(MDB_DEBUG_WRITE))
		mdb_buffer_dump(row_buffer, 0, new_row_size);
	if ((size_t)new_row_size > (old_row_size + mdb_pg_get_freespace(mdb))) {
		fprintf(stderr, "No space left on this page, update will not occur\n");
		return 0;
	}
	/* do it! */
	mdb_replace_row(table, table->cur_row-1, row_buffer, new_row_size);
	return 0; /* FIXME */
}

/**
 * \warning the return code is opposite to convention used elsewhere:
 * @return:
 *       - 0 on success
 *       - 1 on failure
 * \note This might change on next ABI break.
 */
int 
mdb_replace_row(MdbTableDef *table, int row, void *new_row, int new_row_size)
{
MdbCatalogEntry *entry = table->entry;
MdbHandle *mdb = entry->mdb;
int pg_size = mdb->fmt->pg_size;
int rco = mdb->fmt->row_count_offset;
	void *new_pg;
guint16 num_rows;
	int row_start;
	size_t row_size;
int i, pos;

	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(mdb->pg_buf, 0, 40);
		mdb_buffer_dump(mdb->pg_buf, pg_size - 160, 160);
	}
	mdb_debug(MDB_DEBUG_WRITE,"updating row %d on page %lu", row, (unsigned long) table->cur_phys_pg);
	new_pg = mdb_new_data_pg(entry);

	if (new_row_size < 0 || new_row_size > pg_size) {
		g_free(new_pg);
		return 1;
	}
	num_rows = mdb_get_int16(mdb->pg_buf, rco);
	mdb_put_int16(new_pg, rco, num_rows);

	pos = pg_size;

	/* rows before */
	for (i=0;i<row;i++) {
		if (mdb_find_row(mdb, i, &row_start, &row_size)) {
			fprintf(stderr, "mdb_replace_row: invalid row %d on page\n", i);
			g_free(new_pg);
			return 1;
		}
		if (pos < rco + 2 + num_rows * 2 ||
		    row_size > (size_t)(pos - (rco + 2 + num_rows * 2))) {
			fprintf(stderr, "mdb_replace_row: rows do not fit on page\n");
			g_free(new_pg);
			return 1;
		}
		pos -= row_size;
		memcpy((char*)new_pg + pos, mdb->pg_buf + (row_start & OFFSET_MASK), row_size);
		mdb_put_int16(new_pg, rco + 2 + i*2, pos | (row_start & ~OFFSET_MASK));
	}

	/* our row: rows after this one are not validated yet, and the
	 * free-space check in mdb_update_row trusts the last row offset,
	 * so a non-descending offset table can claim space that the rows
	 * before this one have already used. Bound pos here. */
	if (new_row_size > pos - (rco + 2 + num_rows * 2)) {
		fprintf(stderr, "mdb_replace_row: rows do not fit on page\n");
		g_free(new_pg);
		return 1;
	}
	pos -= new_row_size;
	memcpy((char*)new_pg + pos, new_row, new_row_size);
	mdb_put_int16(new_pg, rco + 2 + row*2, pos);
	
	/* rows after */
	for (i=row+1;i<num_rows;i++) {
		if (mdb_find_row(mdb, i, &row_start, &row_size)) {
			fprintf(stderr, "mdb_replace_row: invalid row %d on page\n", i);
			g_free(new_pg);
			return 1;
		}
		if (pos < rco + 2 + num_rows * 2 ||
		    row_size > (size_t)(pos - (rco + 2 + num_rows * 2))) {
			fprintf(stderr, "mdb_replace_row: rows do not fit on page\n");
			g_free(new_pg);
			return 1;
		}
		pos -= row_size;
		memcpy((char*)new_pg + pos, mdb->pg_buf + (row_start & OFFSET_MASK), row_size);
		mdb_put_int16(new_pg, rco + 2 + i*2, pos | (row_start & ~OFFSET_MASK));
	}

	/* almost done, copy page over current */
	memcpy(mdb->pg_buf, new_pg, pg_size);

	g_free(new_pg);

	mdb_put_int16(mdb->pg_buf, 2, mdb_pg_get_freespace(mdb));
	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(mdb->pg_buf, 0, 40);
		mdb_buffer_dump(mdb->pg_buf, pg_size - 160, 160);
	}
	/* drum roll, please */
	if (!mdb_write_pg(mdb, table->cur_phys_pg)) {
		fprintf(stderr, "write failed!\n");
		return 1;
	}
	return 0;
}
static int
mdb_add_row_to_leaf_pg(MdbTableDef *table, MdbIndex *idx, MdbIndexPage *ipg, MdbField *idx_fields, guint32 pgnum, guint16 rownum) 
/*,  guint32 pgnum, guint16 rownum) 
static int
mdb_copy_index_pg(MdbTableDef *table, MdbIndex *idx, MdbIndexPage *ipg)
*/
{
	MdbCatalogEntry *entry = table->entry;
	MdbHandle *mdb = entry->mdb;
	MdbColumn *col;
	guint32 pg_row;
	guint16 row = 0;
	void *new_pg;
	unsigned char key_hash[256];
	int keycol;

	/* reinitial ipg pointers to start of page */
	mdb_index_page_reset(mdb, ipg);
	if (!mdb_read_pg(mdb, ipg->pg))
		return 0;

	/* do we support this index type yet? */
	if (idx->num_keys != 1) {
		fprintf(stderr,"indexes without exactly one key not yet supported, aborting\n");
		return 0;
	}
	keycol = idx->key_col_num[0];
	if (keycol < 1 || (unsigned int)keycol > table->num_cols) {
		fprintf(stderr,"invalid index key column %d, aborting\n", keycol);
		return 0;
	}
	col = g_ptr_array_index (table->columns, keycol - 1);
	if (!col->is_fixed) {
		fprintf(stderr,"variable length key columns not yet supported, aborting\n");
		return 0;
	}
	/* the key, both from the page and from the new row, is copied into
	 * key_hash with the column size from the table definition */
	if (col->col_size < 1 || col->col_size > (int)sizeof(key_hash) ||
			!idx_fields[0].value || idx_fields[0].siz < col->col_size) {
		fprintf(stderr,"invalid index key size %d, aborting\n", col->col_size);
		return 0;
	}

	new_pg = mdb_new_leaf_pg(entry);
	while (mdb_index_find_next_on_page(mdb, ipg)) {

		/* check for compressed indexes.  */
		if (ipg->len < col->col_size + 1) {
			fprintf(stderr,"compressed indexes not yet supported, aborting\n");
			g_free(new_pg);
			return 0;
		}
		if (ipg->offset + ipg->len > mdb->fmt->pg_size) {
			fprintf(stderr,"index entry extends past the end of the page, aborting\n");
			g_free(new_pg);
			return 0;
		}

		pg_row = mdb_get_int32_msb(mdb->pg_buf, ipg->offset + ipg->len - 4);
		/* guint32 pg = pg_row >> 8; */
		row = pg_row & 0xff;
		/* unsigned char iflag = mdb->pg_buf[ipg->offset]; */

		/* turn the key hash back into a value */
		mdb_index_swap_n(&mdb->pg_buf[ipg->offset + 1], col->col_size, key_hash);
		key_hash[col->col_size - 1] &= 0x7f;

		if (mdb_get_option(MDB_DEBUG_WRITE)) {
			mdb_buffer_dump(mdb->pg_buf, ipg->offset, ipg->len);
			mdb_buffer_dump(mdb->pg_buf, ipg->offset + 1, col->col_size);
			mdb_buffer_dump(key_hash, 0, col->col_size);
		}

		memcpy((char*)new_pg + ipg->offset, mdb->pg_buf + ipg->offset, ipg->len);
		ipg->offset += ipg->len;
		ipg->len = 0;

		row++;
	}

	if (!row) {
		fprintf(stderr,"missing indexes not yet supported, aborting\n");
		g_free(new_pg);
		return 0;
	}
	/* the new entry is a flag byte, the key and the 4 byte page/row
	 * written at offset + 5 */
	if (ipg->offset + 1 + col->col_size > mdb->fmt->pg_size ||
			ipg->offset + 9 > mdb->fmt->pg_size ||
			row >= sizeof(ipg->idx_starts) / sizeof(ipg->idx_starts[0])) {
		fprintf(stderr,"no room for the new entry on the index page, aborting\n");
		g_free(new_pg);
		return 0;
	}
	//mdb_put_int16(new_pg, mdb->fmt->row_count_offset, row);
	/* free space left */
	mdb_put_int16(new_pg, 2, mdb->fmt->pg_size - ipg->offset);
	//printf("offset = %d\n", ipg->offset);

	mdb_index_swap_n(idx_fields[0].value, col->col_size, key_hash);
	key_hash[0] |= 0x080;
	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		printf("key_hash\n");
		mdb_buffer_dump(idx_fields[0].value, 0, col->col_size);
		mdb_buffer_dump(key_hash, 0, col->col_size);
		printf("--------\n");
	}
	((char *)new_pg)[ipg->offset] = 0x7f;
	memcpy((char*)new_pg + ipg->offset + 1, key_hash, col->col_size);
	pg_row = (pgnum << 8) | ((rownum-1) & 0xff);
	mdb_put_int32_msb(new_pg, ipg->offset + 5, pg_row);
	ipg->idx_starts[row++] = ipg->offset + ipg->len;
	//ipg->idx_starts[row] = ipg->offset + ipg->len;
	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(mdb->pg_buf, 0, mdb->fmt->pg_size);
	}
	memcpy(mdb->pg_buf, new_pg, mdb->fmt->pg_size);
	mdb_index_pack_bitmap(mdb, ipg);
	if (mdb_get_option(MDB_DEBUG_WRITE)) {
		mdb_buffer_dump(mdb->pg_buf, 0, mdb->fmt->pg_size);
	}
	g_free(new_pg);

	return ipg->len;
}
