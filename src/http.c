/*
  Axel -- A lighter download accelerator for Linux and other Unices

  Copyright 2001-2007 Wilmer van der Gaast
  Copyright 2008      Y Giridhar Appaji Nag
  Copyright 2008-2009 Philipp Hagemeister
  Copyright 2015      Joao Eriberto Mota Filho
  Copyright 2016      Ivan Gimenez
  Copyright 2016      Phillip Berndt
  Copyright 2016      Sjjad Hashemian
  Copyright 2016      Stephen Thirlwall
  Copyright 2017      Antonio Quartulli
  Copyright 2017      David Polverari
  Copyright 2017-2019 Ismael Luceno
  Copyright 2018-2019 Shankar
  Copyright 2026      SiYu Liu <2028566723@qq.com>

  This program is free software; you can redistribute it and/or
  modify it under the terms of the GNU General Public License
  as published by the Free Software Foundation; either version 2
  of the License, or (at your option) any later version.

  In addition, as a special exception, the copyright holders give
  permission to link the code of portions of this program with the
  OpenSSL library under certain conditions as described in each
  individual source file, and distribute linked combinations including
  the two.

  You must obey the GNU General Public License in all respects for all
  of the code used other than OpenSSL. If you modify file(s) with this
  exception, you may extend this exception to your version of the
  file(s), but you are not obligated to do so. If you do not wish to do
  so, delete this exception statement from your version. If you delete
  this exception statement from all source files in the program, then
  also delete it here.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* HTTP control file */

#include "config.h"
#include "axel.h"
#include "http_params.h"

#define HDR_CHUNK 512
#define MAX_HEADERS (64 * 1024)
#define MAX_INFORMATIONAL 8

inline static int
is_default_port(int proto, int port)
{
	return ((proto == PROTO_HTTP &&
		port == PROTO_HTTP_PORT) ||
		(proto == PROTO_HTTPS &&
		port == PROTO_HTTPS_PORT));
}

inline static char
chain_next(const char ***p)
{
	while (**p && !***p)
		++(*p);
	return **p ? *(**p)++ : 0;
}

static void
http_auth_token(char *token, const char *user, const char *pass)
{
	NONSTRING const char base64_encode[64] =
	    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
	    "abcdefghijklmnopqrstuvwxyz" "0123456789+/";
	const char *auth[] = { user, ":", pass, NULL };
	const char **p = auth;

	while (*p) {
		char a = chain_next(&p);
		if (!a)
			break;
		*token++ = base64_encode[a >> 2];
		char b = chain_next(&p);
		*token++ = base64_encode[((a & 3) << 4) | (b >> 4)];
		if (!b) {
			*token++ = '=';
			*token++ = '=';
			break;
		} else {
			char c = chain_next(&p);
			*token++ = base64_encode[((b & 15) << 2)
						 | (c >> 6)];
			if (!c) {
				*token++ = '=';
				break;
			} else
				*token++ = base64_encode[c & 63];
		}
	}
}

int
http_connect(http_t *conn, int proto, char *proxy, char *host, int port,
	     char *user, char *pass, unsigned io_timeout)
{
	const char *puser = NULL, *ppass = "";
	conn_t tconn[1] = {{0}};

	strlcpy(conn->host, host, sizeof(conn->host));
	conn->port = port;
	conn->proto = proto;

	if (proxy && *proxy) {
		if (!conn_set(tconn, proxy)) {
			fprintf(stderr, _("Invalid proxy string: %s\n"), proxy);
			return 0;
		}
		host = tconn->host;
		port = tconn->port;
		proto = tconn->proto;
		puser = tconn->user;
		ppass = tconn->pass;
		conn->proxy = 1;
	}

	if (tcp_connect(&conn->tcp, host, port, PROTO_IS_SECURE(proto),
			conn->local_if, io_timeout) == -1)
		return 0;

	if (*user == 0) {
		*conn->auth = 0;
	} else {
		http_auth_token(conn->auth, user, pass);
	}

	if (!conn->proxy || !puser || *puser == 0) {
		*conn->proxy_auth = 0;
	} else {
		http_auth_token(conn->proxy_auth, puser, ppass);
	}

	return 1;
}

void
http_disconnect(http_t *conn)
{
	tcp_close(&conn->tcp);
}

void
http_get(http_t *conn, char *lurl)
{
	const char *prefix = "", *postfix = "";

	// If host is ipv6 literal add square brackets
	if (is_ipv6_addr(conn->host)) {
		prefix = "[";
		postfix = "]";
	}

	*conn->request->p = 0;
	if (conn->proxy) {
		const char *proto = scheme_from_proto(conn->proto);
		if (is_default_port(conn->proto, conn->port)) {
			http_addheader(conn, "GET %s%s%s%s%s HTTP/1.1", proto,
					prefix, conn->host, postfix, lurl);
		} else {
			http_addheader(conn, "GET %s%s%s%s:%i%s HTTP/1.1",
					proto, prefix, conn->host, postfix,
					conn->port, lurl);
		}
	} else {
		http_addheader(conn, "GET %s HTTP/1.1", lurl);
	}
	if (is_default_port(conn->proto, conn->port))
		http_addheader(conn, "Host: %s%s%s", prefix, conn->host, postfix);
	else
		http_addheader(conn, "Host: %s%s%s:%i", prefix, conn->host,
			       postfix, conn->port);
	http_addheader(conn, "Connection: close");
	if (*conn->auth)
		http_addheader(conn, "Authorization: Basic %s", conn->auth);
	if (*conn->proxy_auth)
		http_addheader(conn, "Proxy-Authorization: Basic %s",
			       conn->proxy_auth);
	http_addheader(conn, "Accept: */*");
	http_addheader(conn, "Accept-Encoding: identity");
	if (conn->lastbyte && conn->firstbyte >= 0) {
		http_addheader(conn, "Range: bytes=%jd-%jd",
			       (intmax_t)conn->firstbyte,
			       (intmax_t)(conn->lastbyte - 1));
	} else if (conn->firstbyte >= 0) {
		http_addheader(conn, "Range: bytes=%jd-",
			       (intmax_t)conn->firstbyte);
	}
}

void
http_addheader(http_t *conn, const char *format, ...)
{
	char s[MAX_STRING];
	va_list params;

	va_start(params, format);
	vsnprintf(s, sizeof(s) - 3, format, params);
	strlcat(s, "\r\n", sizeof(s));
	va_end(params);

	if (abuf_strcat(conn->request, s) < 0) {
		fprintf(stderr, "Out of memory\n");
	}
}

static bool
http_valid_field(const char *line)
{
	size_t len = strspn(line, "!#$%&'*+-.^_`|~"
			    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
	return len && line[len] == ':';
}

/* Each header block is read without consuming any of the body. */
static int
http_read_headers(http_t *conn, size_t *wire_bytes)
{
	size_t len = 0;
	bool saw_cr = false;

	conn->headers->p[0] = '\0';
	while (*wire_bytes < MAX_HEADERS) {
		unsigned char c;
		if (tcp_read(&conn->tcp, &c, 1) != 1) {
			fprintf(stderr, _("Connection gone.\n"));
			return 0;
		}
		++*wire_bytes;
		if (c == '\r' && !saw_cr) {
			saw_cr = true;
			continue;
		}
		if ((saw_cr && c != '\n') ||
		    (c < ' ' && c != '\t' && c != '\n') || c == 0x7f)
			return -1;
		saw_cr = false;

		if (c == '\n' && len && conn->headers->p[len - 1] == '\n')
			return 1;
		if (len + 1 >= MAX_HEADERS)
			return -1;
		if (len + 1 >= conn->headers->len &&
		    abuf_setup(conn->headers, min(conn->headers->len + HDR_CHUNK,
						  (size_t)MAX_HEADERS)) < 0)
			return 0;
		conn->headers->p[len++] = c;
		conn->headers->p[len] = '\0';
	}
	return -1;
}

static int
http_status(const char *headers)
{
	const char *end = strchr(headers, '\n');
	if (!end || end - headers < 12 || strncmp(headers, "HTTP/1.", 7) ||
	    headers[7] < '0' || headers[7] > '9' || headers[8] != ' ' ||
	    headers[9] < '1' || headers[9] > '5' ||
	    headers[10] < '0' || headers[10] > '9' ||
	    headers[11] < '0' || headers[11] > '9' ||
	    (headers + 12 < end && headers[12] != ' '))
		return 0;

	for (const char *line = end + 1; *line; line = strchr(line, '\n') + 1)
		if (!http_valid_field(line))
			return 0;

	return (headers[9] - '0') * 100 + (headers[10] - '0') * 10 +
	       (headers[11] - '0');
}

static const char *
http_find_header(const char *line, const char *header)
{
	size_t len = strlen(header);
	for (; *line; line = strchr(line, '\n') + 1)
		if (strncasecmp(line, header, len) == 0)
			return line + len;
	return NULL;
}

const char *
http_header(const http_t *conn, const char *header)
{
	return http_find_header(conn->headers->p, header);
}

static bool
http_decimal(const char **p, intmax_t *value)
{
	char *end;
	if (**p < '0' || **p > '9')
		return false;
	errno = 0;
	*value = strtoimax(*p, &end, 10);
	*p = end;
	return errno != ERANGE;
}

/* Return -2 if absent or superseded by Transfer-Encoding, -1 if invalid. */
off_t
http_size(http_t *conn)
{
	const char *p = http_header(conn, "Content-Length:");
	intmax_t size;
	if (conn->chunked || !p)
		return -2;
	p += strspn(p, " \t");
	if (!http_decimal(&p, &size) || size >= LLONG_MAX ||
	    p[strspn(p, " \t")] != '\n' ||
	    http_find_header(strchr(p, '\n') + 1, "Content-Length:"))
		return -1;
	return size;
}

static bool
http_chunked_range_matches(http_t *conn)
{
	if (conn->status != 206)
		return conn->firstbyte < 0 || conn->lastbyte == 0;

	const char *p = http_header(conn, "Content-Range:");
	intmax_t first, last, total;
	if (!p || conn->firstbyte < 0)
		return false;
	p += strspn(p, " \t");
	if (strncasecmp(p, "bytes ", 6))
		return false;
	p += 6;
	if (!http_decimal(&p, &first) || *p++ != '-' ||
	    !http_decimal(&p, &last) || *p++ != '/' ||
	    first != conn->firstbyte || last < first ||
	    (conn->lastbyte && last != conn->lastbyte - 1))
		return false;
	if (*p == '*')
		p++;
	else if (!http_decimal(&p, &total) || total <= last || total >= LLONG_MAX)
		return false;
	if (p[strspn(p, " \t")] != '\n' ||
	    http_find_header(strchr(p, '\n') + 1, "Content-Range:"))
		return false;
	conn->chunk.range_remaining = (uintmax_t)(last - first) + 1;
	return true;
}

/* Return 1 on a final response, 0 on an I/O failure, or -1 on invalid framing. */
int
http_exec(http_t *conn)
{
	conn->status = 0;
	conn->chunked = false;
	conn->chunk.phase = HTTP_CHUNK_SIZE;
	conn->chunk.remaining = 0;
	conn->chunk.range_remaining = 0;
	conn->chunk.line_len = 0;
	conn->chunk.trailer_bytes = 0;
	conn->chunk.saw_cr = false;
	if (abuf_setup(conn->headers, 1024) < 0 ||
	    abuf_strcat(conn->request, "\r\n") < 0)
		return 0;
#ifndef NDEBUG
	fprintf(stderr, "--- Sending request ---\n%s--- End of request ---\n",
		conn->request->p);
#endif
	const size_t reqlen = strlen(conn->request->p);
	for (size_t sent = 0; sent < reqlen;) {
		ssize_t bytes = tcp_write(&conn->tcp, conn->request->p + sent,
					  reqlen - sent);
		if (bytes <= 0) {
			if (bytes < 0 && errno == EINTR)
				continue;
			fprintf(stderr, _("Connection gone while writing.\n"));
			return 0;
		}
		sent += bytes;
	}

	size_t wire_bytes = 0;
	for (unsigned informational = 0;; informational++) {
		int result = http_read_headers(conn, &wire_bytes);
		if (!result)
			return 0;
		if (result < 0)
			goto invalid;
		conn->status = http_status(conn->headers->p);
#ifndef NDEBUG
		fprintf(stderr, "--- Reply headers ---\n%s--- End of headers ---\n",
			conn->headers->p);
#endif
		if (conn->status >= 200)
			break;
		if (!conn->status || conn->status == 101 || informational >= MAX_INFORMATIONAL)
			goto invalid;
	}

	/* Redirect and error bodies are discarded by the caller. */
	if (conn->status / 100 != 2 || conn->status == 204)
		return 1;

	const char *encoding = http_header(conn, "Transfer-Encoding:");
	if (encoding) {
		encoding += strspn(encoding, " \t");
		if (strncasecmp(encoding, "chunked", 7) ||
		    encoding[7 + strspn(encoding + 7, " \t")] != '\n' ||
		    http_find_header(strchr(encoding, '\n') + 1, "Transfer-Encoding:"))
			goto invalid;
		conn->chunked = true;
		if (!http_chunked_range_matches(conn))
			goto invalid;
	} else if (http_size(conn) == -1) {
		goto invalid;
	}
	return 1;

 invalid:
	conn->status = 0;
	fprintf(stderr, _("Invalid or unsupported HTTP response framing.\n"));
	return -1;
}

/* Feed one byte into a bounded, CRLF-terminated framing line. */
static int
http_chunk_line(http_chunk_t *chunk, unsigned char c)
{
	if (chunk->saw_cr) {
		if (c != '\n')
			return -1;
		chunk->saw_cr = false;
		chunk->line[chunk->line_len] = '\0';
		return 1;
	}
	if (c == '\r') {
		chunk->saw_cr = true;
		return 0;
	}
	if ((c < ' ' && c != '\t') || c == 0x7f ||
	    chunk->line_len >= sizeof(chunk->line) - 1)
		return -1;
	chunk->line[chunk->line_len++] = c;
	return 0;
}

static bool
http_chunk_size(http_chunk_t *chunk)
{
	char *end;
	const char *line = chunk->line;
	if (!isxdigit((unsigned char)line[0]) ||
	    (line[0] == '0' && (line[1] == 'x' || line[1] == 'X')))
		return false;
	errno = 0;
	chunk->remaining = strtoumax(line, &end, 16);
	return errno != ERANGE && (!*end || end[strspn(end, " \t")] == ';');
}

static bool
http_chunk_framing(http_chunk_t *chunk, unsigned char c)
{
	if (chunk->phase == HTTP_CHUNK_TRAILERS &&
	    ++chunk->trailer_bytes > MAX_HEADERS)
		return false;
	if (chunk->phase == HTTP_CHUNK_DELIMITER && c != (chunk->saw_cr ? '\n' : '\r'))
		return false;
	int status = http_chunk_line(chunk, c);
	if (status <= 0)
		return status == 0;

	switch (chunk->phase) {
	case HTTP_CHUNK_SIZE:
		if (!http_chunk_size(chunk))
			return false;
		chunk->phase = chunk->remaining ? HTTP_CHUNK_DATA : HTTP_CHUNK_TRAILERS;
		break;
	case HTTP_CHUNK_DELIMITER:
		chunk->phase = HTTP_CHUNK_SIZE;
		break;
	case HTTP_CHUNK_TRAILERS:
		if (!chunk->line_len)
			chunk->phase = HTTP_CHUNK_DONE;
		else if (!http_valid_field(chunk->line))
			return false;
		break;
	default:
		return false;
	}
	chunk->line_len = 0;
	return true;
}

/* Decode in place, keeping partial framing across reads. A framing-only read
 * can return zero without completing the response. */
ssize_t
http_read_body(http_t *conn, void *buffer, int size, bool *complete)
{
	*complete = conn->status == 204 || conn->chunk.phase == HTTP_CHUNK_DONE;
	if (*complete)
		return 0;

	ssize_t bytes = tcp_read(&conn->tcp, buffer, size);
	if (!conn->chunked) {
		*complete = bytes == 0;
		return bytes;
	}
	if (bytes <= 0)
		return -1;

	http_chunk_t *chunk = &conn->chunk;
	char *out = buffer, *in = buffer, *end = in + bytes;
	while (in < end && chunk->phase != HTTP_CHUNK_DONE) {
		if (chunk->phase == HTTP_CHUNK_DATA) {
			size_t len = min((uintmax_t)(end - in), chunk->remaining);
			memmove(out, in, len);
			in += len;
			out += len;
			chunk->remaining -= len;
			if (!chunk->remaining)
				chunk->phase = HTTP_CHUNK_DELIMITER;
		} else if (!http_chunk_framing(chunk, (unsigned char)*in++)) {
			return -1;
		}
	}
	*complete = chunk->phase == HTTP_CHUNK_DONE;
	ssize_t decoded = out - (char *)buffer;
	if (conn->status == 206) {
		if ((uintmax_t)decoded > chunk->range_remaining)
			return -1;
		chunk->range_remaining -= decoded;
		if (chunk->remaining > chunk->range_remaining ||
		    (*complete && chunk->range_remaining))
			return -1;
	}
	return decoded;
}

off_t
http_size_from_range(http_t *conn)
{
	const char *i;
	if ((conn->chunked && conn->status != 206) ||
	    (i = http_header(conn, "Content-Range:")) == NULL)
		return -2;

	const char *slash = strchr(i, '/');
	if (!slash || slash > strchr(i, '\n'))
		return -2;
	i = slash + 1;
	intmax_t size;
	if (!http_decimal(&i, &size) || size >= LLONG_MAX ||
	    i[strspn(i, " \t")] != '\n')
		return -3;

	return size;
}

/**
 * Extract file name from Content-Disposition HTTP header.
 *
 * Header format:
 * Content-Disposition: inline
 * Content-Disposition: attachment
 * Content-Disposition: attachment; filename="filename.jpg"
 */
void
http_filename(const http_t *conn, char *filename, size_t size)
{
	const char *header = http_header(conn, "Content-Disposition:");

	http_content_disposition_filename(header, filename, size);
}

inline static char
decode_nibble(char n)
{
	if (n <= '9')
		return n - '0';
	if (n >= 'a')
		n -= 'a' - 'A';
	return n - 'A' + 10;
}

/* Decode%20a%20file%20name */
void
http_decode(char *s)
{
	for (; *s && *s != '%'; s++) ;
	if (!*s)
		return;

	char *p = s;
	do {
		if (!s[1] || !s[2])
			break;
		*p++ = (decode_nibble(s[1]) << 4) | decode_nibble(s[2]);
		s += 3;
		while (*s && *s != '%')
			*p++ = *s++;
	} while (*s == '%');
	*p = 0;
}
