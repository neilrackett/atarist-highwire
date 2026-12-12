#ifndef __HTTP_H__
#define __HTTP_H__

#include "Loader.h"

typedef struct s_http_hdr {
	short    Version;   /* which HTTP */
	long     LoclDate;  /* local time when the header was received */
	long     SrvrDate;  /* remote time from 'Server-Date'          */
	long     Modified;  /* -1 or from 'Last-Modified'  */
	long     Expires;
	long     Size;      /* -1 or from 'Content-Length' */
	MIMETYPE MimeType;  /* -1 or from 'Content-Type'   */
	ENCODING Encoding;  /* 'ENCODING_Unknown' or from 'Content-Type; charset' */
	BOOL     Chunked;   /* FALSE or from 'Transfer-Encoding: chunked' */
	const char * Realm; /* NULL or from 'WWW-Authenticate' */
	const char * Head;  /* the reply, or the text of an error, in Buffer */
	const char * Tail;  /* what came after the header */
	size_t       Tlen;  /* number of bytes in Tail */
	const char * Rdir;
	/* while the header is read */
	int     Reply;
	size_t  Left;
	char  * LnBeg, * LnEnd;
	long    Since;      /* clock() since when nothing came, or 0 */
	char    Buffer[4096];
} HTTP_HDR;

void hhtp_proxy (const char * host, short port);
BOOL http_hasProxy (void);

extern long http_heard; /* clock() when some connection last brought data */

short http_request (LOCATION, HTTP_HDR *, short * p_sock,
                    LOCATION referer, const char * auth, POSTDATA post_buf);
short http_reply   (LOCATION, HTTP_HDR *, short * p_sock,
                    size_t blk_size, long tout_msec);

long     http_date    (const char * buf);
long     http_now     (void);
ENCODING http_charset (const char * buf, size_t len, MIMETYPE *);


#endif /*__HTTP_H__*/
