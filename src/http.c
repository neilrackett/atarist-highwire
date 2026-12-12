/* @(#)highwire/http.c
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#ifdef LATTICE
# define timezone __timezone
#endif

#include "version.h"
#include "file_sys.h"
#include "global.h"
#include "Location.h"
#include "mime.h"
#include "http.h"
#include "inet.h"
#include "scanner.h"
#include "cookie.h"


static LOCATION proxy = NULL;

static long http_heard = 0; /* clock() when some connection last brought data */

extern int __mint; /* MiNTLib: the MiNT version, 0 under TOS */


/*----------------------------------------------------------------------------*/
/* Seconds since 1970 of a UTC date, mon counting from 0, as timegm() gives.
 * MiNTLib has no timegm(), and its mktime() binary-searches every time_t with a
 * localtime() each step, about a million cycles a call on a 68000.
 */
static long
utc_seconds (long year, int mon, int mday, int hour, int min, int sec)
{
	static const short before[] = { 0, 31, 59, 90, 120, 151,
	                                181, 212, 243, 273, 304, 334 };
	long days, y = year -1;

	if (year < 1970 || mon < 0 || mon > 11 || mday < 1) {
		return 0;
	}
	days = (year - 1970) *365 + (y /4 - y /100 + y /400) - 477
	     + before[mon] + mday -1;
	if (mon > 1 && !(year %4) && (year %100 || !(year %400))) {
		days++;
	}
	return ((days *24 + hour) *60 + min) *60 + sec;
}

/*============================================================================*/
/* time(NULL) without its cost under TOS, where MiNTLib gets the GEMDOS clock
 * through mktime() as well.  Under MiNT time() is a cheap system call.
 */
long
http_now (void)
{
	if (!__mint) {
		static BOOL zone = FALSE;
		UWORD d = Tgetdate();
		UWORD t = Tgettime();
		if (!zone) {
			tzset();
			zone = TRUE;
		}
		return utc_seconds (1980 + (d >> 9), ((d >> 5) & 15) -1, d & 31,
		                    t >> 11, (t >> 5) & 63, (t & 31) *2) + timezone;
	}
	return time (NULL);
}


/*============================================================================*/
void
hhtp_proxy (const char * host, short port)
{
	char buf[300];
	sprintf (buf, "http://%.256s:%u", host, (port ? port : 8080u));
	proxy = new_location (buf, NULL);
}

/*============================================================================*/
BOOL
http_hasProxy (void)
{
	return (proxy != NULL);
}


/*============================================================================*/
long
http_date (const char * beg)
{
	/* RFC 2616 grammar:
	HTTP-date    = rfc1123-date | rfc850-date | asctime-date
	rfc1123-date = wkday "," SP date1 SP time SP "GMT"
	rfc850-date  = weekday "," SP date2 SP time SP "GMT"
	asctime-date = wkday SP date3 SP time SP 4DIGIT
	date1        = 2DIGIT SP month SP 4DIGIT
	               ; day month year (e.g., 02 Jun 1982)
	date2        = 2DIGIT "-" month "-" 2DIGIT
	               ; day-month-year (e.g., 02-Jun-82)
	date3        = month SP ( 2DIGIT | ( SP 1DIGIT ))
	               ; month day (e.g., Jun  2)
	time         = 2DIGIT ":" 2DIGIT ":" 2DIGIT
	               ; 00:00:00 - 23:59:59
	wkday        = "Mon" | "Tue" | "Wed"
	             | "Thu" | "Fri" | "Sat" | "Sun"
	weekday      = "Monday" | "Tuesday" | "Wednesday"
	             | "Thursday" | "Friday" | "Saturday" | "Sunday"
	month        = "Jan" | "Feb" | "Mar" | "Apr"
	             | "May" | "Jun" | "Jul" | "Aug"
	             | "Sep" | "Oct" | "Nov" | "Dec"
	*/
	const char mon[][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul",
	                       "Aug", "Sep", "Oct", "Nov", "Dec" };
	struct tm  tm = { 0, 0, 0, -1, -1, -1, 0,0,0 };
	int        hms[3] = { 0, 0, 0 };
	char     * end;
	BOOL       asc;
	short      i;
	long       date;
	
	/* skip weekdays */
	while (isalpha (*beg)) beg++;
	while (isspace (*beg)) beg++;
	
	if (*beg != ',')  { /* asctime-date */
		asc = TRUE;
		
	} else { /* rfc1123-date or rfc850-date */
		asc = FALSE;
		tm.tm_mday = (int)strtol (++beg, &end, 10);
		beg = end;
		if (*beg == '-') beg++;
	}
	
	/* read month */
	while (isspace (*beg)) beg++;
	if (!asc && *beg >= '0' && *beg <= '3') {
		/* exotical date2 format: 2DIGIT "-" 2DIGIT "-" 2/4DIGIT */
		tm.tm_mon = (int)strtol (beg, &end, 10) -1;
		beg = end;
	} else for (i = 0; i < (short)numberof(mon); i++) {
		if (strnicmp (beg, mon[i], 3) == 0) {
			tm.tm_mon = i;
			beg += 3;
			break;
		}
	}
	
	if (asc) {
		tm.tm_mday = (int)strtol (++beg, &end, 10);
		beg = end;
		if (*beg == ',') beg++;
	
	} else {
		if (*beg == '-') beg++;
	}
	
	/* read year */
	if ((tm.tm_year = (int)strtol (beg, &end, 10)) >= 0) {
		if      (tm.tm_year <    70) tm.tm_year += 100;
		else if (tm.tm_year >= 1900) tm.tm_year -= 1900;
	}
	beg = end;
	
	/* read time as hh:mm:ss, each field up to two digits */
	while (isspace (*beg)) beg++;
	for (i = 0; i < 3 && isdigit (*beg); i++) {
		hms[i] = *(beg++) - '0';
		if (isdigit (*beg)) hms[i] = hms[i] *10 + *(beg++) - '0';
		if (*beg != ':') break;
		beg++;
	}

	/* the date is UTC already */
	date = utc_seconds (tm.tm_year + 1900l, tm.tm_mon, tm.tm_mday,
	                    hms[0], hms[1], hms[2]);
	return (date > 0 ? date : 0);
}


/*============================================================================*/
ENCODING
http_charset (const char * beg, size_t len, MIMETYPE * p_type)
{
	MIMETYPE type = 0;
	ENCODING cset = ENCODING_Unknown;
	
	if (!p_type) {
		const char * p = memchr (beg, ';', len);
		if (p) {
			len -= p - beg;
			beg  = p;
			type = MIME_TEXT;
		} else {
			len = 0;
			beg = "";
		}
	
	} else {
		const char * end = beg;
		*p_type = type = mime_byString (beg, &end);
		if ((long)(len -= end - beg) < 0) {
			len = 0;
		} else {
			beg = end;
			while (len > 0 && isspace(*beg)) {
				len--;
				beg++;
			}
		}
		if (len <= 0) beg = "";
	}
	
	if (MIME_Major(type) == MIME_TEXT && *beg == ';') {
		while (--len > 0 && isspace (*(++beg)));
		if (len > 8 && strnicmp (beg, "charset=", 8) == 0) {
			char buf[20];
			WORD n = 0;
			beg += 8;
			len -= 8;
			while (len--) {
				if (isalnum(*beg) || *beg == '-') {
					buf[n++] = *(beg++);
				} else {
					break;
				}
				if (n >= sizeof(buf)) {
					n = 0;
					break;
				}
			}
			buf[n] = '\0';
			cset = scan_encoding (buf, cset);
		}
	}
	
	return cset;
}


/*----------------------------------------------------------------------------*/
static BOOL
content_type (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Content-Type:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		MIMETYPE type;
		ENCODING cset;
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0) {
			cset = http_charset (beg, len, &type);
			if (type) {
				hdr->MimeType = type;
				if (cset) {
					hdr->Encoding = cset;
				}
			}
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
content_length (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Content-Length:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		char  * p;
		long size = strtol (beg += sizeof(token)-1, &p, 10);
		if (size > 0 || (p > beg && *(--p) == '0')) {
			hdr->Size = size;
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}


/*------------------------------------------------------------------------------
 * authenticate and redirect are mutual exclusive and use the same memory.
*/
static BOOL
www_authenticate (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "WWW-Authenticate:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0) {
			const char realm[] = "realm=";
			const char * q = strstr (beg, realm);
			if (q && (len -= (q += sizeof(realm)-1) - beg)  > 0) {
				if (*(beg = q) == '"') {
					q = strchr (++beg, '"');
				} else while (len && !isspace(*q)) {
					len--;
					q++;
				}
				if ((q - beg < len) && (len = q - beg) > 0) {
					char * p = strchr (hdr->Tail, '\0');
					do {
						*(--p) = *(--q);
					} while (--len);
					hdr->Realm = p;
					hdr->Rdir  = NULL;
				}
			}
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
redirect (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Location:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0 && !hdr->Realm) {
			beg += len;
			while (isspace (*(--beg)) && --len);
			if (len) {
				char * p = strchr (hdr->Tail, '\0');
				do {
					*(--p) = *(beg--);
				} while (--len);
				hdr->Rdir = p;
			}
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
transfer_enc (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Transfer-Encoding:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (strnicmp (beg, "chunked", 7) == 0) {
			hdr->Chunked = TRUE;
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
server_date (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Date:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0) {
			hdr->SrvrDate = http_date (beg);
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
last_modified (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Last-Modified:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0) {
			hdr->Modified = http_date (beg);
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static BOOL
expires (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Expires:";
	BOOL       found;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		beg += sizeof(token)-1;
		len -= sizeof(token)-1;
		while (isspace (*beg) && len-- > 0) beg++;
		if (len > 0) {
			if (isdigit (*beg)) { /* invalid format but often used */
				long delta = strtol (beg, NULL, 10);
				if (delta >= 0) {
					hdr->Expires = hdr->SrvrDate + delta;
				}
			} else {
				hdr->Expires = http_date (beg);
			}
		}
		found = TRUE;
	} else {
		found = FALSE;
	}
	return found;
}

/*----------------------------------------------------------------------------*/
static LONG
set_cookie (const char * beg, long len, HTTP_HDR * hdr)
{
	const char token[] = "Set-Cookie:";
	BOOL       found;
	(void)hdr;
	
	if (len >= sizeof(token) && strnicmp (beg, token, sizeof(token)-1) == 0) {
		found = sizeof(token)-1;
	} else {
		found = 0;
	}
	return found;
}


#ifdef USE_INET
/*----------------------------------------------------------------------------*/
/* Sends buf up to *p and starts it over: more than 0 if that went, otherwise
 * the error, -1 when there is none to give.
*/
static long
req_flush (int sock, char * buf, char ** p)
{
	long n = (*p > buf ? inet_send (sock, buf, *p - buf) : 1);
	*p = buf;
	return (n ? n : -1);
}

/* Room for need more bytes at *p, sending what is there if it takes that. */
static long
req_room (int sock, char * buf, char ** p, const char * end, long need)
{
	return (end - *p < need ? req_flush (sock, buf, p) : 1);
}

/*============================================================================*/
/* inet_recv(), noting when a read brings data: a header only times out when
 * no connection has brought any for that long.
*/
long
http_recv (int sock, char * buf, size_t len)
{
	long n = inet_recv (sock, buf, len);
	if (n > 0) {
		http_heard = clock();
	}
	return n;
}

/*----------------------------------------------------------------------------*/
/* Ready for a reply header: what was read of one before is forgotten. */
static void
hdr_start (HTTP_HDR * hdr)
{
	hdr->Version  = 0x0000;
	hdr->SrvrDate = -1;
	hdr->Modified = -1;
	hdr->Expires  = -1;
	hdr->Size     = -1;
	hdr->MimeType = -1;
	hdr->Encoding = ENCODING_Unknown;
	hdr->Chunked  = FALSE;
	hdr->Realm    = NULL;
	hdr->Rdir     = NULL;
	hdr->Head     = hdr->Buffer;
	hdr->Tail     = hdr->Buffer + sizeof(hdr->Buffer) -1;
	hdr->Tlen     = 0;
	hdr->Reply    = 0;
	hdr->Left     = sizeof(hdr->Buffer) -4;
	hdr->LnBeg    = hdr->LnEnd = hdr->Buffer;
	hdr->Since    = 0;
	hdr->Buffer[sizeof(hdr->Buffer) -1] = '\0';
}

/*============================================================================*/
/* Connects and sends the request: 0 and the socket in *p_sock when that went,
 * otherwise the error, described in hdr->Head.  http_reply() then reads the
 * answer.
*/
short
http_request (LOCATION loc, HTTP_HDR * hdr, short * p_sock,
              LOCATION referer, const char * auth, POSTDATA post_buf)
{
	char       * buffer = hdr->Buffer;
	const char * name   = NULL;
	int          sock;
	
	hdr_start (hdr);
	*p_sock = -1;
	
	if ((sock = proxy ? location_open (proxy, NULL)
	                  : location_open (loc, &name)) < 0) {
		UWORD hlen;
		const char * host = location_Host ((proxy ? proxy : loc), &hlen);
		if (sock == -ETIMEDOUT) {
			sprintf (buffer, "<b>Connection timeout</b><p><font size=\"2\">"
			         "<i>%.*s</i> did not answer.  The machine may be down, "
			         "or the way to it may not: if no site answers at all, "
			         "check the TCP/IP stack's gateway and DNS settings."
			         "</font>",
			         (int)hlen, host);
		} else if (sock < -1) {
			sprintf (buffer, "<b>Error: %s</b><p><font size=\"2\">"
			         "Connecting to <i>%.*s</i> failed with the error above "
			         "before anything was sent.</font>",
			         strerror(-sock), (int)hlen, host);
		} else {
			sprintf (buffer, "<b>No route to host</b><p><font size=\"2\">"
			         "<i>%.*s</i> could not be reached.  Usually this means "
			         "the TCP/IP stack is not up, or its gateway or DNS "
			         "server is not set: nothing of the internet can be seen "
			         "from here.</font>",
			         (int)hlen, host);
		}
		return sock;
	
	} else {
		const char rest[] = " HTTP/1.1\r\n";
		const char * meth = (post_buf ? "POST " : "GET ");
		char       * p    = strchr (strcpy (buffer, meth), '\0');
		char       * end  = buffer + sizeof(hdr->Buffer);
		long         len  = 1;
		size_t       n;
		if (proxy) {
			UWORD hlen, port;
			name = location_Host (loc, &hlen);
			p    = strchr (strcpy (p, (loc->Proto == PROT_HTTPS ? "https://"
			                                                    : "http://")),
			               '\0');
			strcpy (p, name);
			p   += hlen;
			/* Without this the proxy is asked for the scheme's own port and
			 * fetches the wrong thing entirely, rather than merely labelling
			 * it wrong. */
			if ((port = location_Port (loc)) != 0) {
				p += sprintf (p, ":%u", (unsigned)port);
			}
		}
		n = sizeof(hdr->Buffer) - (p - buffer) - sizeof(rest);
		n = location_PathFile (loc, p, n);
		p = strchr (strcpy (p + n, rest), '\0');
		
		/* The request is put together in buffer and sent when that is full or
		 * the request is done.  Sent a piece at a time, as it was, each piece
		 * went out as a packet of its own, and every one after the first could
		 * wait on the server's delayed ACK.
		*/
		if ((len = req_room (sock, buffer, &p, end, 1024)) > 0) {
			const char * stack = inet_info();
			/* Screen geometry, so a transcoding proxy can size images for the
			 * display instead of guessing.  UA-pixels/UA-color are the old
			 * MSIE headers rather than modern client hints: those are only
			 * sent after a server advertises Accept-CH, and there is nothing
			 * to negotiate with when the only reader is a proxy that already
			 * knows.  Read per request, so changing resolution is picked up
			 * without a restart. */
			/* color_GreyRamp, not cfg_GreyPalette: the former is what the
			 * screen really has, the latter only what was asked for */
			const char * ua_col = (planes == 1     ? "mono"
			                     : color_GreyRamp  ? "gray"
			                                       : "color");
			/* The shape of one pixel, so a proxy can hand us images already
			 * corrected for a screen that is not square.  It reports what we
			 * will really do, so 1:1 when we would leave the image alone --
			 * the far end then needs no policy, just "if not 1:1, apply it". */
			WORD ua_aspw, ua_asph;
			/* Schemes we will send as absolute URIs on the request line and
			 * expect routed; http is implied and not listed.  Separate from
			 * UA-pixels on purpose: knowing our screen says nothing about
			 * being able to route https, and a proxy that inferred one from
			 * the other would leave https URLs unrewritten for a browser that
			 * cannot fetch them.  True exactly when a proxy is configured,
			 * which is the same condition proto_isFetchable() applies. */
			const char * ua_fetch = (proxy ? "UA-fetch: https\r\n" : "");
			/* RFC 2616 14.23: the port belongs in Host: whenever it is not
			 * the scheme's own, or a name based virtual host serves us as
			 * whatever answers on port 80. */
			UWORD  hostport = location_Port (loc);
			char   portbuf[8];
			portbuf[0] = '\0';
			if (hostport) {
				sprintf (portbuf, ":%u", (unsigned)hostport);
			}
			image_AspectRatio (&ua_aspw, &ua_asph);
			p += sprintf (p,
			      "HOST: %s%s\r\n"
			      "User-Agent: Mozilla 4.0 (compatible; Atari "
			      _HIGHWIRE_FULLNAME_ "/" _HIGHWIRE_VERSION_ " %s)\r\n"
			      /* the q value matters: unweighted, the catch-all lets a
			       * negotiating CDN answer with webp or avif, which we cannot
			       * decode */
			      "Accept: text/html,text/plain,image/gif,image/jpeg,image/png,"
			              "*/*;q=0.5\r\n"
			      /* the socket is handed on to read the body and then closed;
			       * nothing here ever sends a second request down it, so say so
			       * rather than leave an HTTP/1.1 peer holding it open */
			      "Connection: close\r\n"
			      "UA-pixels: %ix%i\r\n"
			      "UA-color: %s%i\r\n"
			      "UA-aspect: %i:%i\r\n"
			      "%s",
			      name, portbuf, (stack ? stack : ""),
			      vdi_dev.xres +1, vdi_dev.yres +1, ua_col, planes,
			      ua_aspw, ua_asph, ua_fetch);
		}
		if (len > 0 && referer) {
			const char text[] = "Referer: ";
			if ((len = req_room (sock, buffer, &p, end, 2048)) > 0) {
				p  = strchr (strcpy (p, text), '\0');
				p += location_FullName (referer, p, end - p -3);
				p  = strchr (strcpy (p, "\r\n"), '\0');
			}
		}
		if (len > 0 && auth) {
			if ((len = req_room (sock, buffer, &p, end,
			                     (long)strlen (auth) + 32)) > 0) {
				p += sprintf (p, "Authorization: Basic %s\r\n", auth);
			}
		}
		if (len > 0 && cfg_AllowCookies) {
			COOKIESET cset;
			WORD      num = cookie_Jar (loc, &cset);
			if (num) {
				WORD i = 0;
				if ((len = req_room (sock, buffer, &p, end, 16)) > 0) {
					p = strchr (strcpy (p, "Cookie: "), '\0');
				}
				while (len > 0 && i < num) {
					COOKIE cookie = cset.Cookie[i++];
					long   need   = cookie->NameLen + cookie->ValueLen + 4;
					if ((len = req_room (sock, buffer, &p, end, need)) <= 0) {
						break;
					} else if (end - p >= need) {
						p += sprintf (p, "%s=%s%s",
						              cookie->NameStr, cookie->ValueStr,
						              (i < num ? "; " : "\r\n"));
					} else { /* buffer isn't large enough */
						if (inet_send (sock, cookie->NameStr, cookie->NameLen) > 0 &&
						    inet_send (sock, "=",             1)               > 0 &&
						    inet_send (sock, cookie->ValueStr,cookie->ValueLen) > 0) {
							p = strchr (strcpy (p, (i < num ? "; " : "\r\n")), '\0');
						} else {
							len = -1;
						}
					}
				}
			}
		}
		if (len > 0 && post_buf) {
			long size = post_buf->BufLength;
			if ((len = req_room (sock, buffer, &p, end,
			                     (long)strlen (post_buf->ContentType) + 64)) > 0) {
				p += sprintf (p,
				              "Content-type: %s\r\n"
				              "Content-length: %li\r\n\r\n",
				              post_buf->ContentType, size);
				if (end - p > size) {
					memcpy (p, post_buf->Buffer, size);
					p += size;
				} else if ((len = req_flush (sock, buffer, &p)) > 0 && size) {
					len = inet_send (sock, post_buf->Buffer, size);
				}
			}
		/* The blank line that ends the headers.  A POST has already put one
		 * ahead of its body, and a second would be two bytes on the wire past
		 * the Content-length just promised.
		*/
		} else if (len > 0) {
			if ((len = req_room (sock, buffer, &p, end, 3)) > 0) {
				p = strchr (strcpy (p, "\r\n"), '\0');
			}
		}
		if (len > 0) {
			len = req_flush (sock, buffer, &p);
		}
		if (len < 0) {
			if (len < -1) {
				sprintf (buffer, "<b>Error: %s</b><p><font size=\"2\">"
				         "The connection was made, but sending the request "
				         "failed with the error above.</font>",
				         strerror(-(int)len));
			} else {
				strcpy (buffer, "<b>Connection error</b><p><font size=\"2\">"
				        "The connection was made, but broke while the "
				        "request was being sent.</font>");
			}
			inet_close (sock);
			
			return (short)len;
		}
	}
	*p_sock = sock;
	return 0;
}

/*============================================================================*/
/* Reads what has come of the reply header to the request http_request() sent,
 * without waiting for more: 0 while it is not all there, then the reply code,
 * or the error, described in hdr->Head.  The socket is closed and *p_sock -1
 * after an error, and left for the body otherwise.
*/
short
http_reply (LOCATION loc, HTTP_HDR * hdr, short * p_sock,
            size_t blk_size, long tout_msec)
{
	char * buffer = hdr->Buffer;
	char * ln_beg = hdr->LnBeg, * ln_end = hdr->LnEnd, * ln_brk = NULL;
	size_t left   = hdr->Left;
	int    reply  = hdr->Reply;
	int    sock   = *p_sock;
	long   n;
	
	while (left) {
		n = http_recv (sock, ln_end, (left <= blk_size ? left : blk_size));
		
		if (n < 0) { /* connection broken */
			if (!reply) {
				reply = (short)n;
			}
			inet_close (sock);
			sock = -1;
			break;
		
		} else if (!n) { /* no data available yet */
			/* Only a stall of all connections counts: a proxy may hold back
			 * this reply while it fetches the others first. */
			clock_t clk = clock();
			if (!hdr->Since) {
				hdr->Since = clk;
			} else if (clk - (http_heard > hdr->Since ? http_heard : hdr->Since)
			           >= (tout_msec * CLK_TCK) /1000) {
				clk -= hdr->Since;
				clk *= 1000 / CLK_TCK;
				sprintf (buffer, "Header %s %i.%03i sec.\n",
				         (reply ? "stalled" : "timeout"),
				         (int)(clk /1000), (int)(clk % 1000));
				inet_close (sock);
				*p_sock = -1;
				return -ETIMEDOUT;
			}
			hdr->LnBeg = ln_beg;
			hdr->LnEnd = ln_end;
			hdr->Left  = left;
			hdr->Reply = reply;
			return 0;
		
		} else {
			hdr->Since = 0;
			ln_brk  = memchr (ln_end, '\n', n);
			ln_end += n;
			left   -= n;
			if (!ln_brk) {
				continue;
			} else {
				*ln_end = '\0';
			}
		}
		
	parse:
		if (!reply) {
			unsigned int major, minor;
			hdr->LoclDate = http_now();
			if (sscanf (ln_beg, "HTTP/%u.%u %i", &major, &minor, &reply) < 3) {
				reply = -1;
				inet_close (sock);
				sock = -1;
				break;
			
			} else {
				hdr->Version = (major <<8) | minor;
				ln_beg = ln_brk +1;
				n      = ln_end - ln_beg +1;
				ln_brk = (n ? memchr (ln_beg, '\n', n) : NULL);
			}
		}
		while (ln_brk) {
			*ln_brk = '\0';
			if (ln_beg == ln_brk || (ln_beg[0] == '\r' && !ln_beg[1])) {
				ln_beg = ln_brk +1;
				hdr->Tail = ln_beg;
				hdr->Tlen = (ln_end > ln_beg ? ln_end - ln_beg : 0);
				left = 0;
				break;
			}
			while (isspace (*ln_beg) && ++ln_beg < ln_brk);
			if ((n = ln_brk - ln_beg) > 0
				 && !content_length  (ln_beg, n, hdr)
				 && !content_type    (ln_beg, n, hdr)
				 && !redirect        (ln_beg, n, hdr)
				 && !transfer_enc    (ln_beg, n, hdr)
				 && !server_date     (ln_beg, n, hdr)
				 && !last_modified   (ln_beg, n, hdr)
				 && !expires         (ln_beg, n, hdr)
				 && !www_authenticate(ln_beg, n, hdr)
				) {
			   long r = (cfg_AllowCookies ? set_cookie (ln_beg, n, hdr) : 0);
			   if (r && r < n) {
					long tdiff = (hdr->SrvrDate > 0
					              ? hdr->LoclDate - hdr->SrvrDate : 0);
					cookie_set (loc, ln_beg + r, n - r, hdr->SrvrDate, tdiff);
			   }
			}
			*ln_brk = '\n';
			ln_beg = ln_brk +1;
			n      = ln_end - ln_beg +1;
			ln_brk = (n ? memchr (ln_beg, '\n', n) : NULL);
		}
		
		if (!left && reply == 100) { /* Continue: the real one follows */
			const char * tail = hdr->Tail;
			size_t       tlen = hdr->Tlen;
			while (tlen > 0 && isspace (*tail)) {
				tlen--;
				tail++;
			}
			hdr_start (hdr);
			memmove (buffer, tail, tlen);
			ln_beg = buffer;
			ln_end = buffer + tlen;
			*ln_end = '\0';
			left   = hdr->Left - tlen;
			reply  = 0;
			if (tlen && (ln_brk = memchr (ln_beg, '\n', tlen)) != NULL) {
				goto parse;
			}
		}
	}
	
	if (reply <= 0) {
		if (!reply) { /* a buffer full without a line */
			reply = -1;
			inet_close (sock);
			sock = -1;
		}
		if (reply == -ECONNRESET) {
			strcpy (buffer, "<b>Connection reset by peer</b><p><font size=\"2\">"
			        "The server hung up before saying anything.</font>");
		} else if (reply < -1) {
			sprintf (buffer, "<b>Receive error: %s</b><p><font size=\"2\">"
			         "The connection was made, but reading the reply failed "
			         "with the error above.  If every site fails this way, "
			         "the TCP/IP stack can probably not reach the internet: "
			         "check its gateway and DNS settings.</font>",
			         strerror(-reply));
		} else {
			strcpy (buffer, "<b>Protocol error</b><p><font size=\"2\">"
			        "The reply received was not HTTP.  Whatever answered "
			        "is not a web server, or the reply was mangled on the "
			        "way here.</font>");
		}
	}
	if (hdr->SrvrDate <= 0) {
		hdr->SrvrDate = (hdr->Modified > 0 ? hdr->Modified : hdr->LoclDate);
	}
	*p_sock = sock;
	return reply;
}
#endif /* USE_INET */
