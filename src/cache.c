#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#include "file_sys.h"
#include "global.h"
#include "Location.h"
#include "cache.h"
#include "mime.h"
#include "http.h"


#define MAGIC_NUM 0x20040824l /* needs to get updated in case the format of *
                               * the cache.idx file changes                 */

static const char base32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

typedef struct s_cache_item * CACHEITEM;
typedef struct s_cache_node * CACHENODE;

struct s_cache_item {
	CACHENODE Node;
	ULONG     NodeHash;
	CACHEITEM NodeNext;
	LOCATION  Location;
	CACHEITEM NextItem;
	CACHEITEM PrevItem;
	size_t    Reffs;
	long      Ident;
	CACHEOBJ  Object;
	size_t    Size;
	long      Date;
	long      Expires;
	void    (*dtor)(void*);
	char      Cached[10];    /* enough for 'ABCD.xyz' */
};

struct s_cache_node {
	CACHENODE BackNode;
	UWORD     NodeMask;
	unsigned  Level4x :8;
	unsigned  Filled  :8;
	union {
		CACHENODE Node;
		CACHEITEM Item;
	}         Array[16];
};

#define item_isMem( citem )   ((citem)->dtor != NULL)

static CACHEITEM __cache_beg = NULL;
static CACHEITEM __cache_end = NULL;
#define            CACHE_MAX ((size_t)100 *1024)
static size_t    __cache_mem_use = 0;
static size_t    __cache_mem_max = 0;
static size_t    __cache_mem_num = 0;
static size_t    __cache_dsk_use = 0;
static size_t    __cache_dsk_max = 0;
static size_t    __cache_dsk_num = 0;
static size_t    __cache_dsk_lim = 0;
static WORD      __cache_changed = FALSE;
static BOOL      __cache_reorder = FALSE; /* only the order is out of date */
static long      __cache_stale   = 0;     /* lines of cache.idx since gone */
static LOCATION  __cache_dir  = NULL;
static char    * __cache_path = NULL;
static char    * __cache_file = NULL;
static long      __cache_fid = 1;


/* functions for cache directory handling */
static BOOL cache_flush  (CACHEITEM);
static void cache_build  (void);
static BOOL cache_remove (long num, long use);

/* search tree handling */
static CACHEITEM * tree_slot (LOCATION);
static CACHEITEM   tree_item (LOCATION);
static CACHENODE tree_insert (CACHEITEM, LOCATION);
static void      tree_remove (CACHEITEM);


/*******************************************************************************
 *
 *   General setup and information.
*/

/*============================================================================*/
void
cache_setup (const char * dir, size_t mem_max, size_t dsk_max, size_t dsk_lim)
{
	if (!dir && !mem_max && !dsk_max && !dsk_lim) {
#ifdef DEBUG
		puts ("Setting cache defaults:");
#endif
		if (!__cache_mem_max) {
			mem_max = CACHE_MAX;
#ifdef DEBUG
			printf ("  Memory: %lu bytes\n", mem_max);
#endif
		}
		if (!__cache_dir) {
#ifdef DEBUG
			puts (" Disk: (disabled)");
#endif
		} else if (!__cache_dsk_max) {
			dsk_max = 2L*1024*1024;
			dsk_lim = 200;
#ifdef DEBUG
			printf ("  Disk: %lu bytes, %lu files.\n", dsk_max, dsk_lim);
#endif
		}
	}
	
	if (mem_max) {
		if ((long)(__cache_mem_max = (long)Malloc (-1) /2) < 0) {
			__cache_mem_max = 0;
		} else if (__cache_mem_max > mem_max) {
			__cache_mem_max = mem_max;
		}
#ifdef DEBUG
		printf ("cache mem %lu\n", __cache_mem_max);
#endif
	}
	
	if (dsk_max) {
		__cache_dsk_max = dsk_max;
		__cache_dsk_lim = (dsk_lim ? dsk_lim : 500);
	}
	
	if (dir && *dir && !__cache_dir) {
		size_t plen = strlen (dir);
		if ((__cache_path = malloc (plen +14)) != NULL) {
			memcpy (__cache_path, dir, plen);
			if (__cache_path[plen-1] != '/' && __cache_path[plen-1] != '\\') {
				__cache_path[plen++] = (strchr (__cache_path, '/') ? '/' : '\\');
			}
			__cache_file = __cache_path + plen;
			strcpy (__cache_file, "cache.idx");
			if ((__cache_dir = new_location (__cache_path, NULL)) != NULL) {
				cache_build();
			}
		}
	}
	
	if (__cache_dir && __cache_dsk_max
	    && (__cache_dsk_num > __cache_dsk_lim ||
	        __cache_dsk_use > __cache_dsk_max)) {
		BOOL update = cache_remove (__cache_dsk_num - __cache_dsk_lim,
		                            __cache_dsk_use - __cache_dsk_max);
		if (update) {
			cache_flush (NULL);
		}
	}
}

/*============================================================================*/
const char *
cache_DirInfo(void)
{
	return (__cache_dir ? location_Path (__cache_dir, NULL) : NULL);
}


/******************************************************************************/


/*----------------------------------------------------------------------------*/
static CACHEITEM
create_item (LOCATION loc, CACHEOBJ object, size_t size, void (*dtor)(void*))
{
	CACHEITEM citem;
	
	if (dtor) {
		if (!object) {
#ifdef DEBUG
			puts ("create_item(): mem item without object!");
#endif
			return NULL;
		}
	} else {
		if (object) {
#ifdef DEBUG
			puts ("create_item(): disk item with object!");
#endif
			return NULL;
		}
	}
	
	citem = malloc (sizeof (struct s_cache_item));
	if (citem && tree_insert (citem, loc)) {
		citem->Location = location_share (loc);
		citem->Reffs    = 1;
		citem->Ident    = 0;
		citem->Object   = object;
		citem->Size     = size;
		citem->Date     = 0;
		citem->Expires  = 0;
		citem->dtor     = dtor;
		if (item_isMem (citem)) {
			__cache_mem_num++;
			__cache_mem_use += size;
		} else {
			__cache_dsk_num++;
			__cache_dsk_use += size;
		}
		if (__cache_beg) __cache_beg->PrevItem = citem;
		else             __cache_end           = citem;
		citem->PrevItem = NULL;
		citem->NextItem = __cache_beg;
		__cache_beg     = citem;
		
		citem->Cached[0] = '\0';
	
	} else if (citem) {   /* memory exhausted */
		free (citem);
		citem = NULL;
	}
	return citem;
}

/*----------------------------------------------------------------------------*/
static void
destroy_item (CACHEITEM citem)
{
	
	tree_remove (citem);
	
	if (citem->PrevItem) citem->PrevItem->NextItem = citem->NextItem;
	else                 __cache_beg               = citem->NextItem;
	if (citem->NextItem) citem->NextItem->PrevItem = citem->PrevItem;
	else                 __cache_end               = citem->PrevItem;
	
	if (item_isMem (citem)) {
		if (citem->Object) {
			(*citem->dtor)(citem->Object);
		}
		__cache_mem_num--;
		__cache_mem_use -= citem->Size;
	
	} else { /* citem is (probably) on disk */
		if (citem->Cached[0]) {
			strcpy (__cache_file, citem->Cached);
			unlink (__cache_path);
			__cache_changed = TRUE;
			__cache_stale++;
		}
		free_location ((LOCATION*)&citem->Object);
		__cache_dsk_num--;
		__cache_dsk_use -= citem->Size;
	}
	free_location (&citem->Location);
	free (citem);
}

/*----------------------------------------------------------------------------*/
static BOOL
item_reorder (CACHEITEM citem)
{
	if (!citem->PrevItem) {
		return FALSE; /* already at the begin */
	}
	citem->PrevItem->NextItem = citem->NextItem;
	if (citem->NextItem) citem->NextItem->PrevItem = citem->PrevItem;
	else                 __cache_end               = citem->PrevItem;
	__cache_beg->PrevItem = citem;
	citem->PrevItem       = NULL;
	citem->NextItem       = __cache_beg;
	__cache_beg           = citem;
	
	return (__cache_reorder = TRUE);
}


/*----------------------------------------------------------------------------*/
static BOOL
cache_throw (long size)
{
	CACHEITEM citem = __cache_end;
#ifdef DEBUG
	BOOL      single;
	if (size > 0) {
		printf ("cache_throw(%li):\n", size);
		single = FALSE;
	} else {
		single = TRUE;
	}
#endif
	while (citem) {
		CACHEITEM prev = citem->PrevItem;
		if (!citem->Reffs && item_isMem (citem)) {
#ifdef DEBUG
			if (single) {
				printf ("cache_throw(): %li '%s'\n",
				        citem->Size, citem->Location->File);
			} else {
				printf ("%7lu '%s'\n", citem->Size, citem->Location->File);
			}
#endif
			size -= citem->Size;
			destroy_item (citem);
			if (size <= 0) return TRUE;
		}
		citem = prev;
	}
#ifdef DEBUG
	if (single) {
		puts ("cache_throw(): giving up");
	} else {
		puts ("    ... giving up");
	}
#endif
	return FALSE;
}


/*============================================================================*/
CACHED
cache_insert (LOCATION loc, long ident, long lc_ident,
              CACHEOBJ * object, size_t size, void (*dtor)(void*))
{
	CACHEITEM citem;
	
	if (!__cache_mem_max) {
		cache_setup (NULL,0,0,0);
	}
	if (__cache_mem_use + size > __cache_mem_max) {
		cache_throw (__cache_mem_use + size - __cache_mem_max);
	}
	
	if ((citem = create_item (loc, *object, size, dtor)) == NULL) {
		return NULL;
	}
	citem->Ident = ident;
	*object      = NULL;
	if (lc_ident) {
		CACHEITEM nitem = citem->NodeNext;
		while (nitem) {
			if (nitem->Cached[0]) {
				if (nitem->Ident) {
#ifdef DEBUG
					printf ("cache_insert(%s): ident already set.\n", loc->FullName);
#endif
				}
				nitem->Ident    = lc_ident;
				__cache_changed = TRUE;
				break;
			}
			nitem = nitem->NodeNext;
		}
		if (!nitem) {
#ifdef DEBUG
			printf ("cache_insert(%s): local not found.\n", loc->FullName);
#endif
		}
	}
	
	return citem->Object;
}


/*----------------------------------------------------------------------------*/
static LOCATION
cache_location (CACHEITEM citem)
{
	if (!citem->Object && citem->Cached[0]) {
		citem->Object = new_location (citem->Cached, __cache_dir);
	}
	return citem->Object;
}

/*============================================================================*/
CACHED
cache_lookup (LOCATION loc, long ident, long * opt_found)
{
	CACHEITEM * p_array = tree_slot (loc);
	CACHEITEM * p_cache = p_array;
	CACHEITEM * p_found = NULL;
	CACHEITEM   citem;

	if (opt_found) {
		*opt_found = 0;
	}

	while ((citem = *p_cache) != NULL) {
		if (location_equal (loc, citem->Location)) {
			if (ident ? ident == citem->Ident : citem->Cached[0] != '\0') {
				p_found = p_cache;
				break;
			} else if (opt_found /*&& citem->Ident*/) {
				if (citem->Cached[0] == '\0') {
					p_found = p_cache;
				 } else {
				 	*opt_found = citem->Ident;
				 }
			}
		}
		p_cache = &citem->NodeNext;
	}
	if (p_found) {
		citem = *p_found;
		if (p_found != p_array) {
			*p_found        = citem->NodeNext;
			citem->NodeNext = *p_array;
			*p_array        = citem;
		}
		item_reorder (citem);
		if (opt_found) {
			*opt_found = citem->Ident;
		}
		return (ident ? citem->Object : (CACHED)cache_location (citem));
	}
	return NULL;
}


/*============================================================================*/
CACHED
cache_bound (CACHED cached, LOCATION * exchange)
{
	CACHEITEM citem = __cache_beg;

	while (citem) {
		if (cached == citem->Object) {
			citem->Reffs++;
			if (exchange && *exchange != citem->Location) {
				free_location (exchange);
				*exchange = location_share (citem->Location);
			}
			return citem->Object;
		}
		citem = citem->NextItem;
	}
	return NULL;
}


/*============================================================================*/
CACHEOBJ
cache_release (CACHED * p_object, BOOL erase)
{
	CACHEOBJ object = NULL;
	CACHED   cached = *p_object;

	if (cached) {
		CACHEITEM citem = __cache_beg;
		while (citem) {
			if (citem->Object == cached) {
				if ((!citem->Reffs || !--citem->Reffs) && erase) {
					if (item_isMem (citem)) {
						destroy_item (citem);
					} else if (!citem->Cached[0]) {
#ifdef DEBUG
						puts ("cache_release(): item is busy!");
#endif
					} else {
						destroy_item (citem);
						cache_flush (NULL);
					}
				}
				*p_object = NULL;
				break;
			}
			citem = citem->NextItem;
		}
	}
	if (__cache_mem_use > __cache_mem_max) {
		cache_throw (__cache_mem_use - __cache_mem_max);
	}
	return object;
}


/*============================================================================*/
size_t
cache_clear (CACHED this_n_all)
{
	size_t    num   = 0;
	size_t    dsk   = 0;
	CACHEITEM citem = __cache_beg;

	while (citem) {
		CACHEITEM next = citem->NextItem;
		if (!citem->Reffs && (item_isMem (citem) || citem->Cached[0])
		    && (!this_n_all || this_n_all == citem->Object)) {
			if (!item_isMem (citem)) {
				if (!citem->Cached[0]) {
					citem = next;
					continue;   /* skip this, busy item */
				}
				dsk++;
			}
			destroy_item (citem);
			num++;
			if (this_n_all) break;
		}
		citem = next;
	}
	if (dsk) {
		cache_flush (NULL);
	}
	return num;
}


/*============================================================================*/
size_t
cache_info (size_t * size, CACHEINF * p_info)
{
	size_t num = __cache_mem_num + __cache_dsk_num;
	if (p_info) {
		CACHEINF info = (num ? malloc (sizeof(struct s_cache_info) * num) : NULL);
		if ((*p_info = info) != NULL) {
			size_t    n     = num;
			CACHEITEM citem = __cache_beg;
			do {
				info->Source  = citem->Location;
				info->Ident   = (item_isMem (citem) ?citem->Ident :  0ul);
				info->Used    = citem->Reffs;
				info->Cached  = (citem->Cached[0] ? citem->Cached : NULL);
				info->Local   = (item_isMem (citem) ? NULL : citem->Object);
				info->Date    = citem->Date;
				info->Expires = citem->Expires;
				info->Object  = citem->Object;
				info->Size    = citem->Size;
				citem = citem->NextItem;
				info++;
			} while (--n);
		}
	}
	if (size) {
		*size = __cache_mem_use /*+ __cache_dsk_use*/;
	}
	return num;
}


/*============================================================================*/
CRESULT
cache_exclusive (LOCATION loc)
{
	CACHEITEM citem = tree_item (loc);
	CRESULT   res;
	
	if (citem) {
		res = (!citem->Object ? CR_BUSY : CR_LOCAL);
#ifdef DEBUG
		printf ("cache_exclusive(%s): %s\n",
		        loc->FullName, (res == CR_BUSY ? "busy" : "found"));
#endif
	} else {
		create_item (loc, NULL, 0uL, (void(*)(void*))0);
		res = CR_NONE;
#ifdef DEBUG
		printf ("cache_exclusive(%s) set\n", loc->FullName);
#endif
	}
	return res;
}

/*============================================================================*/
void
cache_abort (LOCATION loc)
{
	CACHEITEM citem = tree_item (loc);
	
	if (!citem) {
#ifdef DEBUG
		printf ("cache_abort(%s): not found!\n", loc->FullName);
#endif
	
/*>>>>>>>>>> DEBUG */
	} else if (citem->Object || citem->Cached[0]) {
#ifdef DEBUG
		printf ("cache_abort(%s): not busy!\n", loc->FullName);
#endif
	
	} else if (citem->Size) {
#ifdef DEBUG
		printf ("cache_abort(%s): has size %lu!\n", loc->FullName, citem->Size);
#endif
	
/*<<<<<<<<<< DEBUG */
	} else {
#ifdef DEBUG
		printf ("cache_abort(%s)\n", loc->FullName);
#endif
		destroy_item (citem);
	}
}

/*============================================================================*/
LOCATION
cache_assign (LOCATION src, void * data, size_t size,
              const char * type, long date, long expires)
{
	LOCATION  loc   = NULL;
	CACHEITEM citem = tree_item (src);
	
	if (!citem) {
#ifdef DEBUG
		printf ("cache_assign(%s): not found!\n", src->FullName);
#endif
	
	} else if (citem->Object) {
#ifdef DEBUG
		printf ("cache_assign(%s): already in use!\n", src->FullName);
#endif
	
	} else {
		if (__cache_dir) {
			char   buf[1024];
			int    fh;
			char * p = citem->Cached;
			short  n = 15; /* 5bit * (4 -1) = one million possible files, */
			do {           /* should be enough                            */
				*(p++) = base32[(__cache_fid >>n) & 0x1F];
			} while ((n -= 5) >= 0);
			if (type && *type) {
				*(p++) = '.';
				strcpy (p, type);
			} else {
				*p = '\0';
			}
			if (!__cache_dsk_max) {
				cache_setup (NULL,0,0,0);
			}
			if (__cache_dsk_num >= __cache_dsk_lim ||
			    __cache_dsk_use + size > __cache_dsk_max) {
				cache_remove (__cache_dsk_num +1 - __cache_dsk_lim,
				              __cache_dsk_use + size - __cache_dsk_max);
			}
			loc = new_location (citem->Cached, __cache_dir);
			location_FullName (loc, buf, sizeof(buf));
			if ((fh = open (buf, O_RDWR|O_CREAT|O_TRUNC|O_RAW, 0666)) >= 0) {
				write (fh, data, size);
				close (fh);
				__cache_fid++;
				citem->Object  = loc;
				citem->Size    = size;
				citem->Date    = date;
				citem->Expires = expires;
				citem->Reffs--;
				__cache_dsk_use += size;
				cache_flush (citem);
			} else {
				free_location (&loc);
			}
		}
		if (!loc) { /* either no cache dir set or file couldn't be written */
			citem->Cached[0] = '\0';
			destroy_item (citem);
		}
	}
	return loc;
}

/*============================================================================*/
void
cache_expires (LOCATION loc, long date)
{
	CACHEITEM citem = tree_item (loc);
	if (!citem) {
#ifdef DEBUG
		printf ("cache_expires(%s): not found!\n", loc->FullName);
#endif
	} else if (date > 0 || !citem->Expires) {
		citem->Expires = date;
		__cache_changed = TRUE;
	}
}

#ifdef CACHETEST
/*============================================================================*/
/* Reproduces, without a network, what an image on a cold cache actually asks
 * the cache.  A downloaded picture leaves two entries for one location: the
 * file it was fetched into, and the decoded copy held in memory.  An image
 * whose tag declares no size cannot name the decoded copy, so it asks with a
 * key of 0.  The question is whether that finds the memory entry.
*/
static void
selftest_report (const char * what, CRESULT res, CACHEINF info)
{
	printf ("  %-22s res=%02x %s%s%s%s ident=%08lx object=%s\n", what, (int)res,
	        (res & CR_BUSY  ? "BUSY "  : ""), (res & CR_LOCAL ? "LOCAL " : ""),
	        (res & CR_FOUND ? "FOUND " : ""), (res & CR_MATCH ? "MATCH " : ""),
	        info->Ident, (info->Object ? "yes" : "no"));
}

void
cache_selftest (void)
{
	struct s_cache_info info;
	LOCATION loc;
	CACHEOBJ obj;
	long     hash = 0xFF00E00EuL;   /* img_hash(14,14,-1), a 14x14 with alpha */
	char     file[64];
	CRESULT  res;

	printf ("CACHETEST begin\n");
	printf ("  cache dir: %s\n", (cache_DirInfo() ? cache_DirInfo() : "(none)"));

	/* Any location will do: cache_query() looks only at whether an entry is
	 * held in memory or on disk, never at the protocol.  A local one avoids
	 * needing the network overlay, which is not loaded this early. */
	loc = new_location ("C:\\BULLET02.GIF", NULL);
	printf ("  location: %s\n", (loc ? "made" : "NULL"));
	if (!loc) { printf ("CACHETEST end\n"); return; }

	if ((obj = malloc (64)) == NULL) {
		printf ("  no memory\nCACHETEST end\n");
		return;
	}
	memset (file, 0xA5, sizeof(file));
	memset (obj,  0x5A, 64);

	res = cache_exclusive (loc);
	printf ("  reserved for download: res=%02x\n", (int)res);

	printf ("  assigning the downloaded file...\n");
	cache_assign (loc, file, sizeof(file), "gif", 0, 0);
	printf ("  assigned\n");

	printf ("  inserting the decoded copy...\n");
	cache_insert (loc, hash, 0, &obj, 64, free);
	printf ("  inserted\n");

	res = cache_query (loc, 0, &info);
	selftest_report ("unsized image asks", res, &info);

	res = cache_query (loc, hash, &info);
	selftest_report ("sized image asks", res, &info);

	/* Now put the downloaded file back at the head of the chain, which is what
	 * a lookup of it does, and ask again.  On a page being loaded the file is
	 * touched over and over, so this is the order that matters. */
	cache_lookup (loc, 0, NULL);
	printf ("  -- downloaded file moved to the head of the chain --\n");

	res = cache_query (loc, 0, &info);
	selftest_report ("unsized image asks", res, &info);

	res = cache_query (loc, hash, &info);
	selftest_report ("sized image asks", res, &info);

	printf ("CACHETEST end\n");
}
#endif


/*============================================================================*/
CRESULT
cache_query (LOCATION loc, long ident, CACHEINF info)
{
	CACHEITEM citem = *tree_slot (loc);
	CACHEITEM found = NULL;
	CRESULT   res_d = CR_NONE, res_m = CR_NONE;
	
	info->Source  = NULL;
	info->Ident   = 0;
	info->Used    = 0;
	info->Cached  = NULL;
	info->Local   = NULL;
	info->Date    = 0;
	info->Expires = 0;
	info->Object  = NULL;
	info->Size    = 0;
	
	while (citem) {
		if (location_equal (loc, citem->Location)) {
			if (!item_isMem (citem)) {
				/* Asked without an ident, this used to stop at the first entry
				 * held on disk, which is the file the page was fetched into.
				 * The decoded copy of the same location can sit further down
				 * the chain, and stopping here never reached it: an image whose
				 * tag declares no size has no ident to ask with, so it missed
				 * its own decode and was decoded again for every instance.
				 * Keep the first entry on disk, as before, but carry on until
				 * there is something in memory to report as well.
				*/
				if (ident || !res_d) {
					if (citem->Cached[0]) {
						found         = citem;
						info->Cached  = citem->Cached;
						info->Local   = cache_location (citem);
						info->Date    = citem->Date;
						info->Expires = citem->Expires;
						res_d         = CR_LOCAL;
					} else {
						res_d         = CR_BUSY;
					}
					if (!info->Ident) {
						info->Ident  = citem->Ident;
					}
					if (!ident || !info->Source) {
						info->Source = citem->Location;
					}
				}
				if ((!ident && info->Object) || (res_m == CR_MATCH)) break;
			
			} else if (ident == citem->Ident || !info->Object) {
				info->Object = citem->Object;
				info->Ident  = citem->Ident;
				info->Size   = citem->Size;
				if (ident != citem->Ident) {
					if (!ident || !info->Source) {
						info->Source = citem->Location;
					}
					res_m     = CR_FOUND;
				} else {
					info->Source = citem->Location;
					res_m     = CR_MATCH;
					if (res_d) break;
				}
			}
		}
		citem = citem->NodeNext;
	}
	if (found) {
		item_reorder (found);
	}
	return (res_d | res_m);
}


/*******************************************************************************
 *
 *   Functions for cache directory handling.
*/

/*------------------------------------------------------------------------------
 * Write the index.cfg file.
 *
 * A new item is appended even while other changes wait: rewriting the whole
 * index for each download, as every cache hit and eviction made it do, cost a
 * Mega STE more than the download once the cache was full.  The rest is
 * written at exit, or once lines of evicted files come to a quarter of it;
 * cache_build() drops those, so a crash leaves nothing wrong behind.
*/
static BOOL
cache_flush (CACHEITEM citem)
{
	FILE * file;
	BOOL   single;
	
	if (citem && __cache_stale <= (long)__cache_dsk_num /4 + 16) {
		file   = fopen (__cache_dir->FullName, "rb+");
		single = TRUE;
	} else {
		citem  = __cache_end;
		file   = fopen (__cache_dir->FullName, "wb");
		single = FALSE;
	}
	if (!file) {
#ifdef DEBUG
		puts ("cache_flush(): open failed.");
#endif
		return FALSE;
	}
	if (!__cache_dsk_num) {
		__cache_fid = 1;
	}
	fprintf (file, "%08lX:%08lX\n", MAGIC_NUM, __cache_fid);
	if (single) {
		fseek (file, 0, SEEK_END);
	} else {
		location_wrIdx (NULL, NULL); /* reset location database */
	}
	while (citem) {
		if (!item_isMem (citem) && citem->Cached[0]) {
			if (location_wrIdx (file, citem->Location)) {
				fprintf (file, "$%08lX$%08lX$%08lX$%08lX$/%s\n", citem->Ident,
				         citem->Size, citem->Date, citem->Expires, citem->Cached);
				if (single) break;
			}
		} else if (single) {
#ifdef DEBUG
			puts ("cache_flush(): invalid item.");
#endif
			break;
		}
		citem = citem->PrevItem;
	}
	fclose (file);
	if (!single) {
		__cache_changed = FALSE;
		__cache_reorder = FALSE;
		__cache_stale   = 0;
	}
	
	return TRUE;
}

/*------------------------------------------------------------------------------
 * Exit handler
*/
static void
_exit_flush (void)
{
	CACHEITEM citem = __cache_beg;
	time_t    locl  = http_now();
	while (citem && citem->Object) {
		CACHEITEM next = citem->NextItem;
		if (!item_isMem(citem) && citem->Expires && citem->Expires < locl) {
			destroy_item (citem);
		}
		citem = next;
	}
	if (__cache_dir && (__cache_changed == TRUE || __cache_reorder)) {
		cache_flush (NULL);
	}
	if (mem_TidyUp) { /* usefull for debugging */
		citem = __cache_beg;
		while (citem) {
			CACHEITEM next = citem->NextItem;
			if (!item_isMem (citem)) {
				citem->Cached[0] = '\0';
			}
			destroy_item (citem);
			citem = next;
		}
		free_location (&__cache_dir);
	}
}

/*----------------------------------------------------------------------------*/
static long
read_hex (char ** ptr)
{
	char * p = (**ptr == '$' ? *ptr + 1 : NULL);
	long   n = (p ? strtoul (p, &p, 16) : -2);
	if (p > *ptr +1 && *p == '$') *ptr = p;
	return n;
}

/*----------------------------------------------------------------------------*/
static void
clear_dir (void)
{
	DTA * old = Fgetdta(), dta;
	Fsetdta (&dta);
	strcpy (__cache_file, "*.*");
	if (Fsfirst (__cache_path, 0x0000) == E_OK) do {
		if ((strchr (base32, toupper (dta.d_fname[0])) &&
		     strchr (base32, toupper (dta.d_fname[1])) &&
		     strchr (base32, toupper (dta.d_fname[2])) &&
		     strchr (base32, toupper (dta.d_fname[3])) &&
		     (!dta.d_fname[4] || (dta.d_fname[4] == '.')))
		    || stricmp (dta.d_fname, "cache.idx") == 0) {
			strcpy  (__cache_file,  dta.d_fname);
			Fdelete (__cache_path);
		}
	} while (Fsnext() == E_OK);
	Fsetdta (old);
}

/*----------------------------------------------------------------------------*/
/* The number a cache file is named after, or -1 if the name is not one. */
static long
file_num (const char * name)
{
	long num = 0;
	int  i;
	for (i = 0; i < 4; i++) {
		const char * p = (name[i] ? strchr (base32, toupper (name[i])) : NULL);
		if (!p) {
			return -1;
		}
		num = (num << 5) | (p - base32);
	}
	return (!name[4] || name[4] == '.' ? num : -1);
}

static int
cmp_num (const void * a, const void * b)
{
	long d = *(const long *)a - *(const long *)b;
	return (d < 0 ? -1 : d > 0);
}

/*----------------------------------------------------------------------------*/
/* The numbers of the cache files that are there, sorted, in one pass over the
 * directory; NULL if they could not be had, and then none is taken as gone.
*/
static long *
files_present (size_t * count)
{
	DTA  * old  = Fgetdta(), dta;
	long * list = malloc (256 * sizeof(long));
	size_t num  = 0, max = 256;
	*count = 0;
	Fsetdta (&dta);
	strcpy (__cache_file, "*.*");
	if (!list || Fsfirst (__cache_path, 0x0000) != E_OK) { /* not even idx */
		Fsetdta (old);
		free (list);
		return NULL;
	}
	do {
		long n = file_num (dta.d_fname);
		if (n < 0) {
			continue;
		} else if (num == max) {
			long * l = realloc (list, (max += 256) * sizeof(long));
			if (!l) {
				Fsetdta (old);
				free (list);
				return NULL;
			}
			list = l;
		}
		list[num++] = n;
	} while (Fsnext() == E_OK);
	Fsetdta (old);
	qsort (list, num, sizeof(long), cmp_num);
	*count = num;
	return list;
}

/*------------------------------------------------------------------------------
 * Read the index.cfg file and create all cache structures.
*/
static void
cache_build (void)
{
	FILE * file = fopen (__cache_path, "rb");
	if (file) {
		char hdr[20] = "", * p = hdr;
		if (!(fgets (hdr, (int)sizeof(hdr) -1, file)
		      && strtoul (p, &p, 16) == MAGIC_NUM && *(p++) == ':'
		      && (__cache_fid = strtoul (p, &p, 16)) > 0 && p == hdr +17
		      && (hdr[17] == '\n' || hdr[17] == '\r'))) {
			__cache_fid = 0l;
			fclose (file);
			file = NULL;
			if (hdr[0]) {
				hwUi_info ("cache::build()", " \n"
				           "The cache is out of date and will be cleared now.\n"
				           "This might need some time.\n");
			}
			clear_dir();
		}
	}
	
	if (file) {
		time_t locl = http_now();
		size_t n_on = 0;
		long * on   = files_present (&n_on);
		while (!feof (file)) {
			char buf[1024];
			LOCATION loc = location_rdIdx (file);
			if (!fgets (buf, (int)sizeof(buf) -1, file)) {
				if (loc) {
#ifdef DEBUG
					puts ("cache_setup(): idx truncated.");
#endif
					free_location (&loc);
				}
			} else {
				char * ptr  = buf;
				long   num;
				long  ident = read_hex (&ptr);
				long   size = read_hex (&ptr);
				long   date = read_hex (&ptr);
				long   expr = read_hex (&ptr);
				size_t len  = strlen   (++ptr);
				while (len && isspace (ptr[len-1])) ptr[--len] = '\0';
				
				if (size < 0 || date < 0 || expr < -1) {
#ifdef DEBUG
					puts ("cache_setup(): idx corrupted.");
#endif
					free_location (&loc);
					break;
				
				} else if (!loc) { /* outdated or invalid */
					strcpy (__cache_file, ptr +1);
					unlink (__cache_path);
					__cache_changed = TRUE;
				
				} else if (expr && expr <= locl) { /* Expired */
					free_location (&loc);
					strcpy (__cache_file, ptr +1);
					unlink (__cache_path);
					__cache_changed = TRUE;
				
				} else if (on && (num = file_num (ptr +1)) >= 0
				           && !bsearch (&num, on, n_on, sizeof(long), cmp_num)) {
					free_location (&loc);     /* evicted after the last rewrite */
					__cache_changed = TRUE;
				
				} else {
					CACHEITEM item = create_item (loc, NULL, size,(void(*)(void*))0);
					if (!item) {
#ifdef DEBUG
						puts ("cache_setup(): create failed.");
#endif
						free_location (&loc);
						break;
					} else {
						strcpy (item->Cached, ptr +1);
						item->Ident   = ident;
						item->Date    = date;
						item->Expires = expr;
						item->Reffs--;
					}
				}
			}
		}
		fclose (file);
		free (on);
	
	} else { /* !file */
		__cache_changed = TRUE;
	}
	
	/* The exit flush is wanted every time now, not only when the index was
	 * rewritten here: what is left to it is no longer written as it happens. */
	if (__cache_changed && !cache_flush (NULL)) {
		free_location (&__cache_dir);
		__cache_changed = FALSE;
		if (mem_TidyUp) { /* usefull for debugging */
			atexit (_exit_flush);
		}
	} else {
		atexit (_exit_flush);
	}
}

/*------------------------------------------------------------------------------
 * Delete files to meet the cache limits.
*/
static BOOL
cache_remove (long num, long use)
{
	long      cnt   = 0;
	CACHEITEM citem = __cache_end;
	while (citem) {
		CACHEITEM prev = citem->PrevItem;
		if (!item_isMem (citem) && !citem->Reffs && citem->Cached[0]) {
			use -= citem->Size;
			num--;
			destroy_item (citem);
			cnt++;
			if (num <= 0 && use <= 0) break;
		}
		citem = prev;
	}
	return (cnt > 0);
}


/*******************************************************************************
 *
 *   Search tree handling (sorted by LOCATION)
*/


/* root node, take care that ALL elements are zero-ed at startup! */
static struct s_cache_node __tree_base = {
	NULL, 0x0000, 0, 0,
	{	{NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL},
		{NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL}, {NULL} }
};

/*----------------------------------------------------------------------------*/
static CACHENODE
tree_node (ULONG hash, UWORD * p_idx)
{
	CACHENODE node = &__tree_base;
	UWORD     idx  = hash & 0xF;
	while (node->NodeMask & (1 << idx)) { /* go through the tree */
		node = node->Array[idx].Node;
		idx  = (hash >>= 4) & 0xF;
	}
	*p_idx = idx;
	return node;
}

/*------------------------------------------------------------------------------
 * Return the pointer to the linked list where the location belongs to.
*/
static CACHEITEM *
tree_slot (LOCATION loc)
{
	UWORD     idx;
	CACHENODE node = tree_node (location_Hash (loc), &idx);
	return &node->Array[idx].Item;
}

/*------------------------------------------------------------------------------
 * Returns the cache item fro the tree.
*/
static CACHEITEM
tree_item (LOCATION loc)
{
	UWORD     idx;
	CACHENODE node  = tree_node (location_Hash (loc), &idx);
	CACHEITEM citem = node->Array[idx].Item;
	while (citem && (item_isMem (citem) ||
	                 !location_equal (loc, citem->Location))) {
		citem = citem->NodeNext;
	}
	return citem;
}

/*------------------------------------------------------------------------------
 * Insert the cache item in the search tree and expand the tree if necessary.
*/
static CACHENODE
tree_insert (CACHEITEM citem, LOCATION loc)
{
	UWORD     idx;
	ULONG     hash  = location_Hash (loc);
	CACHENODE node  = tree_node (hash, &idx);
	CACHEITEM nitem = node->Array[idx].Item;
	
	if (nitem && nitem->NodeHash != hash) {
		do {
			CACHENODE back = node;
			CACHEITEM temp;
			if ((node = malloc (sizeof(struct s_cache_node))) != NULL) {
				back->Array[idx].Node = node;
				back->NodeMask       |= (1 << idx);
				node->BackNode = back;
				node->NodeMask = 0x0000;
				node->Level4x  = back->Level4x +4;
				node->Filled   = 1;
				memset (node->Array, 0, sizeof(node->Array));
				node->Array[(nitem->NodeHash >> node->Level4x) & 0xF].Item = nitem;
				temp = nitem;
				do {
					temp->Node = node;
				} while ((temp = temp->NodeNext) != NULL);
				idx = (hash >> node->Level4x) & 0xF;
			}
		} while (node->Array[idx].Item);
	}
	if (node) {
		citem->Node          = node;
		citem->NodeHash      = hash;
		if ((citem->NodeNext = node->Array[idx].Item) == NULL) {
			node->Filled++;
		}
		node->Array[idx].Item = citem;
	}
	return node;
}

/*------------------------------------------------------------------------------
 * Remove cache item from the search tree and remove empty nodes.
*/
static void
tree_remove (CACHEITEM citem)
{
	CACHENODE node = citem->Node;
	ULONG     hash = citem->NodeHash;
	UWORD     idx  = (hash >> node->Level4x) & 0xF;

	if (node->Array[idx].Item != citem) {
		CACHEITEM * nptr = &node->Array[idx].Item;
		while (*nptr) {
			if (*nptr == citem) {
				*nptr = citem->NodeNext;
				break;
			}
			nptr = &(*nptr)->NodeNext;
		}

	} else if ((node->Array[idx].Item = citem->NodeNext) == NULL) {
		node->Filled--;
		while (!node->Filled && node->BackNode) {
			CACHENODE back = node->BackNode;
			free (node);
			node = back;
			idx  = (hash >> node->Level4x) & 0xF;
			node->Array[idx].Node = NULL;
			node->NodeMask       &= ~(1 << idx);
			node->Filled--;
		}
	}
}
