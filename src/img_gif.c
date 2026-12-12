/* @(#)highwire/img_gif.c
 *
 * GIF decoder.  giflib took about 520 cycles a pixel on a 68000: it walked each
 * code's prefix chain once for its first character and again to put it out,
 * through a stack.  Here each code keeps its length and first character, so its
 * string is written once, backwards, straight into the row.
 */
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

static BOOL decGif_start (const char * file, IMGINFO info);
static BOOL decGif_read  (IMGINFO, CHAR * buffer);
static void decGif_quit  (IMGINFO);

static DECODER _decoder_gif = {
	DECODER_CHAIN,
	{ MIME_IMG_GIF, 0 },
	decGif_start
};
#undef  DECODER_CHAIN
#define DECODER_CHAIN &_decoder_gif

#ifdef __GNUC__
# define COLD __attribute__((noinline))  /* out of decGif_read's registers */
#else
# define COLD
#endif

#define GIF_CODES 4096
#define GIF_FBUF  4096

typedef struct gif_ent GIFENT;
struct gif_ent {          /* the string of a code */
	GIFENT * link;        /* the entry for all of it but the last */
	CHAR     first;
	CHAR     last;
	short    length;
};

typedef struct {
	int      fh;
	CHAR   * fptr, * fend; /* what is left of fbuf                      */
	CHAR   * bptr, * bend; /* what is left of the image data in block   */
	BOOL     blk_end;      /* the sub-block of length 0 has been read   */
	ULONG    bits;         /* read but not used yet, the lowest first   */
	long     nbits;
	long     size;         /* of a code, in bits                        */
	short    mask;
	short    clear;        /* the clear code; the end code follows it   */
	GIFENT * next;         /* the entry to be defined next              */
	GIFENT * limit;        /* where the codes need a bit more           */
	GIFENT * prev;         /* the code before, NULL after a clear       */
	BOOL     done;         /* end code, end of data or an error         */
	UWORD    pend;         /* pixels of a string left for the next row  */
	CHAR   * pptr;
	GIFENT   tab   [GIF_CODES +1]; /* the last for the codes after a full table */
	CHAR     str   [GIF_CODES];    /* a string that goes past a row's end */
	CHAR     rgb   [256 *3];
	CHAR     block [2 + 255];      /* what was left of one sub-block, the next */
	CHAR     fbuf  [GIF_FBUF];
} GIFDEC;


/*----------------------------------------------------------------------------*/
/* n bytes of the file to dst, or past them if dst is NULL. */
static BOOL
gif_get (GIFDEC * g, CHAR * dst, size_t n)
{
	while (n) {
		size_t k = g->fend - g->fptr;
		if (!k) {
			long r = read (g->fh, g->fbuf, GIF_FBUF);
			if (r <= 0) {
				return FALSE;
			}
			g->fptr = g->fbuf;
			g->fend = g->fbuf + r;
			k       = r;
		}
		if (k > n) {
			k = n;
		}
		if (dst) {
			memcpy (dst, g->fptr, k);
			dst += k;
		}
		g->fptr += k;
		n       -= k;
	}
	return TRUE;
}

static int
gif_byte (GIFDEC * g)
{
	CHAR c;
	return (gif_get (g, &c, 1) ? c : -1);
}

/*----------------------------------------------------------------------------*/
/* Past a chain of sub-blocks, the one of length 0 included. */
static BOOL
gif_skip (GIFDEC * g)
{
	int n;
	while ((n = gif_byte (g)) > 0) {
		if (!gif_get (g, NULL, n)) {
			return FALSE;
		}
	}
	return (n == 0);
}

/*----------------------------------------------------------------------------*/
/* Moves what is left of the image data in block to its start and adds the next
 * sub-block, if there is one. */
static void COLD
gif_block (GIFDEC * g)
{
	short left = g->bend - g->bptr;
	int   n    = (g->blk_end ? 0 : gif_byte (g));
	if (left > 0) {
		memmove (g->block, g->bptr, left);
	}
	if (n <= 0 || !gif_get (g, g->block + left, n)) {
		g->blk_end = TRUE;
		n = 0;
	}
	g->bptr = g->block;
	g->bend = g->block + left + n;
}

/*----------------------------------------------------------------------------*/
static void
gif_clear (GIFDEC * g)
{
	g->size = 0;
	while ((1 << ++g->size) <= g->clear +1);
	g->mask  = (1 << g->size) -1;
	g->limit = g->tab + g->mask +1;
	g->next  = g->tab + g->clear +2;
	g->prev  = NULL;
}

/*----------------------------------------------------------------------------*/
/* The code size grows, or the table is full and the codes that follow define
 * nothing. */
static void COLD
gif_grow (GIFDEC * g)
{
	if (g->size < 12) {
		g->size++;
		g->mask  = (g->mask << 1) | 1;
		g->limit = g->tab + g->mask +1;
	} else {
		g->next  = g->tab + GIF_CODES;
		g->limit = g->next +1;
	}
}

/*----------------------------------------------------------------------------*/
/* The string of ent that goes past the end of the row: its start for the row,
 * the rest for the next. */
static CHAR * COLD
gif_split (GIFDEC * g, GIFENT * ent, CHAR * row, CHAR * end)
{
	UWORD  len = ent->length;
	UWORD  n   = end - row;
	CHAR * p   = g->str + len;
	do {
		*(--p) = ent->last;
		ent    = ent->link;
	} while (p > g->str);
	memcpy (row, g->str, n);
	g->pptr = g->str + n;
	g->pend = len - n;
	return end;
}


/*----------------------------------------------------------------------------*/
static BOOL
decGif_start (const char * file, IMGINFO info)
{
	CHAR     buf[13];
	GIFDEC * g;
	short    depth = 0, transp = -1;
	int      fh = open (file, O_RDONLY);

	if (fh < 0) {
		return FALSE;
	} else if (read (fh, buf, 13) != 13 || memcmp (buf, "GIF8", 4) != 0
	           || (buf[4] != '7' && buf[4] != '9') || buf[5] != 'a') {
		close (fh);
		return FALSE;   /* not a GIF, another decoder may know it */
	} else if ((g = malloc (sizeof (GIFDEC))) == NULL) {
		close (fh);
		return TRUE;
	}
	g->fh   = fh;
	g->fptr = g->fend = g->fbuf;
	if (buf[10] & 0x80) {           /* global colour table */
		depth = (buf[10] & 7) +1;
		if (!gif_get (g, g->rgb, 3 << depth)) {
			depth = -1;
		}
	}

	while (depth >= 0) {
		int c = gif_byte (g);

		if (c == 0x21) {               /* extension */
			int label = gif_byte (g);
			if (label == 0xF9) {        /* graphic control */
				int n = gif_byte (g);
				if (n < 4 || !gif_get (g, g->block, n)) break;
				if (g->block[0] & 1) {
					transp = g->block[3];
				}
			}
			if (label < 0 || !gif_skip (g)) break;

		} else if (c == 0x2C) {        /* image descriptor */
			UWORD img_w, img_h;
			short mcs;
			if (!gif_get (g, buf, 9)) break;
			img_w = buf[4] | (buf[5] << 8);
			img_h = buf[6] | (buf[7] << 8);
			if (buf[8] & 0x80) {        /* local colour table */
				depth = (buf[8] & 7) +1;
				if (!gif_get (g, g->rgb, 3 << depth)) break;
			}
			mcs = gif_byte (g);
			if (!depth || mcs < 1 || mcs > 8 ||
			    !img_w || img_w >= 4096 || !img_h || img_h >= 4096) break;

			g->clear   = 1 << mcs;
			g->blk_end = FALSE;
			g->bptr    = g->bend = g->block;
			g->bits    = 0;
			g->nbits   = 0;
			g->done    = FALSE;
			g->pend    = 0;
			for (c = 0; c < g->clear; c++) {
				g->tab[c].link   = NULL;
				g->tab[c].first  = g->tab[c].last = c;
				g->tab[c].length = 1;
			}
			g->tab[c].length = g->tab[c +1].length = 0; /* clear and end */
			gif_clear (g);

			info->_priv_data = g;
			info->read       = decGif_read;
			info->quit       = decGif_quit;
			info->ImgWidth   = img_w;
			info->ImgHeight  = img_h;
			info->NumComps   = 1;
			info->BitDepth   = depth;
			info->NumColors  = 1 << depth;
			info->Palette    = g->rgb;
			info->PalRpos    = 0;
			info->PalGpos    = 1;
			info->PalBpos    = 2;
			info->PalStep    = 3;
			info->Transp     = transp;
			info->Interlace  = (buf[8] & 0x40 ? 8 : 0);
			return TRUE;

		} else {                       /* trailer, or something broken */
			break;
		}
	}
	close (fh);
	free (g);
	return TRUE;
}

/*----------------------------------------------------------------------------*/
static BOOL
decGif_read (IMGINFO info, CHAR * buffer)
{
	GIFDEC * g     = info->_priv_data;
	GIFENT * tab   = g->tab;
	CHAR   * row   = buffer;
	CHAR   * end   = row + info->ImgWidth;
	CHAR   * bptr  = g->bptr;
	CHAR   * blast = g->bend -1;     /* where a pair of bytes can start before */
	ULONG    bits  = g->bits;
	long     nbits = g->nbits;
	long     size  = g->size;
	short    mask  = g->mask;
	GIFENT * next  = g->next;
	GIFENT * prev  = g->prev;
	
	if (g->pend) {                 /* the end of a string from the row before */
		UWORD n = (g->pend < info->ImgWidth ? g->pend : info->ImgWidth);
		memcpy (row, g->pptr, n);
		row     += n;
		g->pptr += n;
		g->pend -= n;
	}
	if (g->done) {
		return (row == end);
	}
	while (row < end) {
		GIFENT * ent;
		short    len;
		
		if (nbits < size) {         /* two bytes at a time while there are */
			if (bptr >= blast) {
				g->bptr = bptr;
				gif_block (g);
				bptr  = g->bptr;
				blast = g->bend -1;
			}
			if (bptr < blast) {
				bits  |= (ULONG)(bptr[0] | (bptr[1] << 8)) << nbits;
				bptr  += 2;
				nbits += 16;
			} else if (bptr == blast) {
				bits  |= (ULONG)*(bptr++) << nbits;
				nbits += 8;
			}
			if (nbits < size) {
				g->done = TRUE;
				break;
			}
		}
		ent    = &tab[(short)bits & mask];
		bits >>= size;
		nbits -= size;
		
		if (ent >= next || !ent->length) { /* clear, end, or not defined yet */
			if (ent == g->tab + g->clear) {
				gif_clear (g);
				size  = g->size;
				mask  = g->mask;
				next  = g->next;
				prev  = NULL;
				continue;
			} else if (ent != next || !prev) {
				g->done = TRUE;          /* the end, or a broken code */
				break;
			}
			/* the string before and its own first character, as below */
			ent->link   = prev;
			ent->first  = ent->last = prev->first;
			ent->length = prev->length +1;
		}
		
		len = ent->length;
		if (len == 1) {
			*(row++) = ent->last;
		} else if (row + len <= end) {
			CHAR   * p = row + len;
			GIFENT * e = ent;
			do {
				*(--p) = e->last;
				e      = e->link;
			} while (p > row);
			row += len;
		} else {
			row = gif_split (g, ent, row, end);
		}
		if (prev) {
			/* the string before and the first character of this one */
			next->link   = prev;
			next->first  = prev->first;
			next->last   = ent->first;
			next->length = prev->length +1;
			if (++next == g->limit) {
				g->size = size;
				g->mask = mask;
				g->next = next;
				gif_grow (g);
				size = g->size;
				mask = g->mask;
				next = g->next;
			}
		} else if (next == g->limit) { /* after the first code too, as giflib */
			g->size = size;
			g->mask = mask;
			gif_grow (g);
			size = g->size;
			mask = g->mask;
		}
		prev = ent;
	}
	g->bptr  = bptr;
	g->bits  = bits;
	g->nbits = nbits;
	g->size  = size;
	g->mask  = mask;
	g->next  = next;
	g->prev  = prev;
	
	return (row == end);
}

/*----------------------------------------------------------------------------*/
static void
decGif_quit (IMGINFO info)
{
	GIFDEC * g = info->_priv_data;
	if (g) {
		close (g->fh);
		free (g);
		info->_priv_data = NULL;
	}
}
