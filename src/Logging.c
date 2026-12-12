/* @(#)highwire/Logging.c
 *
 * This module provides logging functionality for the HighWire HTML browser.
 * It's usefull to inform the user about rendering time, HTML errors, ...
 * It's possible to extend this to a log file, opend on an user command.
 * Rainer Seitel, 2002-04-15
 */


#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "global.h"
#include "Logging.h"


/* With key F7 the user can switch on logging, keyinput.c.
 */
BOOL logging_is_on = FALSE;

/* Set by LOG_FILE.  The console is the screen on real hardware, so a run that
 * needs reading afterwards -- or that ends in a crash -- has nowhere to go
 * otherwise.  Colour escapes are left out of the file: they are VT52, and in a
 * text file they are just noise.
 */
static int log_fd = -1;

void log_setfile (const char * path)
{
	if (log_fd >= 0) {
		close (log_fd);
		log_fd = -1;
	}
	if (path && *path
	    && (log_fd = open (path, O_WRONLY|O_CREAT|O_TRUNC, 0666)) >= 0) {
		logging_is_on = TRUE;
	}
}


/* Each line is put together here and written in one go, its newlines as CRLF.
 * Through stdio every piece of it was a text mode write of its own, and MiNTLib
 * asks fstat() about the handle before each, which under TOS converts a date
 * with mktime(): about a million cycles a write on a 68000.  Nothing is held
 * back, so a run that crashes still leaves every line before it.
 */
static void
log_line (int fd, const char * head, const char * fmt, va_list args,
          const char * tail)
{
	char   buf[1024];
	char   out[sizeof(buf) *2];
	char * s = buf;
	char * d = out;
	size_t len;

	strcpy (buf, head);
	len = strlen (buf);
	vsnprintf (buf + len, sizeof(buf) - len, fmt, args);
	len = strlen (buf);
	if (len + strlen (tail) < sizeof(buf)) {
		strcpy (buf + len, tail);
	}
	while (*s) {
		if (*s == '\n') *(d++) = '\r';
		*(d++) = *(s++);
	}
	write (fd, out, d - out);
}


void init_logging(void)
{
	if (logging_is_on) {
		write (1, "\33H\33v", 4);  /* cursor home, enable line wrap */
	}
}


/* errprintf() is for possible errors in HighWire.
 * Same parameters as printf().
 *
 * VT52 console text colors: 0: white, 1: red, 2: green, 3: yellow, 4: blue,
 * 5: magenta, 6: cyan, 7: light grey, 8: dark grey, 9: dark red,
 * 10':': dark green, 11';': ochre, 12'<': dark blue, 13'=': dark magenta,
 * 14'>': dark cyan, 15'?': black.
 */
void errprintf(const char *s, ...)
{
	va_list arglist;

	/* Without a console the VT52 output would scribble over the GEM screen,
	 * so keep quiet unless the user asked for logging.
	 */
	if (!logging_is_on) return;

	va_start(arglist, s);
	if (log_fd >= 0) {
		log_line (log_fd, "HighWire: ", s, arglist, "");
	} else if (!ignore_colours) {
		/* print error line in red, then back to black */
		log_line (2, "\33c7\33b1HighWire: ", s, arglist, "\33b?");
	} else {
		/* print "HighWire:" inverse */
		log_line (2, "\33pHighWire:\33q ", s, arglist, "");
	}
	va_end(arglist);
}


/* logprintf() is for verbose information for the user.
 * Display on users request.
 * Same parameters as printf().
 */
void logprintf(const short color, const char *s, ...)
{
	va_list arglist;

	if (!logging_is_on) return;

	va_start(arglist, s);
	if (log_fd >= 0) {
		log_line (log_fd, "HighWire: ", s, arglist, "");
	} else if (!ignore_colours) {
		/* print "HighWire:" in blue, the rest in 'color', then back to black */
		char head[] = "\33c7\33b4HighWire:\33b? ";
		head[sizeof(head) -3] = (char)color;
		log_line (1, head, s, arglist, "\33b?");
	} else {
		/* print "HighWire:" inverse */
		log_line (1, "\33pHighWire:\33q ", s, arglist, "");
	}
	va_end(arglist);
}
