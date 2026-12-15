/*
 * util.c - Buffers, HTTP/cookie/query helpers, JSON helpers, OpenSSL crypto, and Postgres wrappers.
 */
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

/* ---- Dynamic buffer -------------------------------------------------------------------------- */

void w2_buf_init(w2_buf *b) {
	memset(b, 0, sizeof(*b));
}

void w2_buf_free(w2_buf *b) {
	if (!b) return;
	free(b->data);
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
	b->oom = false;
}

static bool w2_buf_reserve(w2_buf *b, size_t extra) {
	if (b->oom) return false;
	if (extra > SIZE_MAX - b->len - 1) {
		b->oom = true;
		return false;
	}
	size_t need = b->len + extra + 1;
	if (need <= b->cap) return true;
	size_t ncap = b->cap ? b->cap : 256;
	while (ncap < need) {
		if (ncap > SIZE_MAX / 2) {
			ncap = need;
			break;
		}
		ncap *= 2;
	}
	char *nb = realloc(b->data, ncap);
	if (!nb) {
		b->oom = true;
		return false;
	}
	b->data = nb;
	b->cap = ncap;
	return true;
}

void w2_buf_append(w2_buf *b, const void *data, size_t len) {
	if (!b || (!data && len > 0)) return;
	if (!w2_buf_reserve(b, len)) return;
	if (len > 0) memcpy(b->data + b->len, data, len);
	b->len += len;
	b->data[b->len] = '\0';
}

void w2_buf_append_str(w2_buf *b, const char *s) {
	if (!s) return;
	w2_buf_append(b, s, strlen(s));
}

void w2_buf_append_char(w2_buf *b, char c) {
	w2_buf_append(b, &c, 1);
}

void w2_buf_appendf(w2_buf *b, const char *fmt, ...) {
	if (!b || b->oom || !fmt) return;
	va_list ap, ap2;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	char stack[512];
	int n = vsnprintf(stack, sizeof(stack), fmt, ap);
	va_end(ap);
	if (n < 0) {
		va_end(ap2);
		return;
	}
	if ((size_t)n < sizeof(stack)) {
		va_end(ap2);
		w2_buf_append(b, stack, (size_t)n);
		return;
	}
	if (!w2_buf_reserve(b, (size_t)n)) {
		va_end(ap2);
		return;
	}
	vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	b->len += (size_t)n;
}

void w2_buf_append_json_str(w2_buf *b, const char *s) {
	w2_buf_append_char(b, '"');
	if (s) {
		for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
			switch (*p) {
			case '"':
				w2_buf_append_str(b, "\\\"");
				break;
			case '\\':
				w2_buf_append_str(b, "\\\\");
				break;
			case '\b':
				w2_buf_append_str(b, "\\b");
				break;
			case '\f':
				w2_buf_append_str(b, "\\f");
				break;
			case '\n':
				w2_buf_append_str(b, "\\n");
				break;
			case '\r':
				w2_buf_append_str(b, "\\r");
				break;
			case '\t':
				w2_buf_append_str(b, "\\t");
				break;
			default:
				if (*p < 0x20) {
					w2_buf_appendf(b, "\\u%04x", (unsigned)*p);
				} else {
					w2_buf_append_char(b, (char)*p);
				}
				break;
			}
		}
	}
	w2_buf_append_char(b, '"');
}

void w2_buf_append_html_esc(w2_buf *b, const char *s) {
	if (!s) return;
	for (const char *p = s; *p; p++) {
		switch (*p) {
		case '&':
			w2_buf_append_str(b, "&amp;");
			break;
		case '<':
			w2_buf_append_str(b, "&lt;");
			break;
		case '>':
			w2_buf_append_str(b, "&gt;");
			break;
		case '"':
			w2_buf_append_str(b, "&quot;");
			break;
		case '\'':
			w2_buf_append_str(b, "&#39;");
			break;
		default:
			w2_buf_append_char(b, *p);
			break;
		}
	}
}

/* ---- HTTP helpers ---------------------------------------------------------------------------- */

const char *w2_req_header(const hw_app_http_req *req, const char *name) {
	if (!req || !req->headers || !name) return NULL;
	for (size_t i = 0; i < req->header_count; i++) {
		if (req->headers[i].name && strcasecmp(req->headers[i].name, name) == 0) {
			return req->headers[i].value ? req->headers[i].value : "";
		}
	}
	return NULL;
}

int w2_resp_add_header(hw_app_http_resp *resp, const char *line) {
	if (!resp || !line || resp->extra_header_count >= HW_APP_MAX_HEADERS) return -1;
	if (strchr(line, '\r') || strchr(line, '\n')) return -1;
	int n = snprintf(resp->extra_headers[resp->extra_header_count], HW_APP_MAX_HDR_LINE, "%s", line);
	if (n < 0 || (size_t)n >= HW_APP_MAX_HDR_LINE) return -1;
	resp->extra_header_count++;
	return 0;
}

int w2_resp_set_bytes(hw_app_http_resp *resp, int status, const char *ctype, const void *data, size_t len) {
	if (!resp || (!data && len > 0)) return -1;
	resp->status = status;
	if (ctype && !strchr(ctype, '\r') && !strchr(ctype, '\n')) {
		snprintf(resp->content_type, sizeof(resp->content_type), "%s", ctype);
	}
	if (len < HW_APP_INLINE_BODY && (!resp->body || resp->body == resp->inline_body)) {
		resp->body = resp->inline_body;
		resp->body_cap = HW_APP_INLINE_BODY - 1;
		if (len > 0) memcpy(resp->body, data, len);
		resp->body[len] = '\0';
		resp->body_len = len;
		return 0;
	}
	if (len > resp->body_cap || resp->body == resp->inline_body) {
		uint8_t *old_heap = (resp->body && resp->body != resp->inline_body) ? resp->body : NULL;
		uint8_t *nb = realloc(old_heap, len + 1);
		if (!nb) return -1;
		resp->body = nb;
		resp->body_cap = len;
	}
	if (len > 0) memcpy(resp->body, data, len);
	if (resp->body) resp->body[len] = '\0';
	resp->body_len = len;
	return 0;
}

int w2_resp_set_buf(hw_app_http_resp *resp, int status, const char *ctype, w2_buf *b) {
	if (!b || b->oom) {
		w2_buf_free(b);
		return w2_resp_error(resp, 500, "Out of memory");
	}
	int rc = w2_resp_set_bytes(resp, status, ctype, b->data ? b->data : "", b->len);
	w2_buf_free(b);
	return rc;
}

int w2_resp_json(hw_app_http_resp *resp, int status, const char *json) {
	if (!resp || !json) return -1;
	return w2_resp_set_bytes(resp, status, "application/json; charset=utf-8", json, strlen(json));
}

int w2_resp_json_buf(hw_app_http_resp *resp, int status, w2_buf *b) {
	if (!b || b->oom) {
		w2_buf_free(b);
		return w2_resp_error(resp, 500, "Out of memory");
	}
	int rc = w2_resp_set_bytes(resp, status, "application/json; charset=utf-8", b->data ? b->data : "{}", b->len);
	w2_buf_free(b);
	return rc;
}

int w2_resp_error(hw_app_http_resp *resp, int status, const char *message) {
	w2_buf b;
	w2_buf_init(&b);
	w2_buf_append_str(&b, "{\"message\":");
	w2_buf_append_json_str(&b, message ? message : "Error");
	w2_buf_append_char(&b, '}');
	return w2_resp_json_buf(resp, status, &b);
}

int w2_resp_redirect(hw_app_http_resp *resp, int status, const char *location) {
	if (!resp || !location) return -1;
	if (strchr(location, '\r') || strchr(location, '\n')) return -1;
	char hdr[HW_APP_MAX_HDR_LINE];
	int n = snprintf(hdr, sizeof(hdr), "Location: %s", location);
	if (n < 0 || (size_t)n >= sizeof(hdr)) return -1;
	(void)w2_resp_add_header(resp, hdr);
	return w2_resp_set_bytes(resp, status, "text/plain; charset=utf-8", "", 0);
}

void w2_resp_apply_cors(const w2_ctx *ctx, hw_app_http_resp *resp) {
	if (!ctx || !ctx->cfg.host_cors) {
		(void)w2_resp_add_header(resp, "Access-Control-Allow-Origin: *");
	}
	(void)w2_resp_add_header(resp, "Access-Control-Allow-Methods: GET, HEAD, OPTIONS");
}

void w2_resp_apply_iso(hw_app_http_resp *resp, const char *path) {
	if (!path || strncmp(path, "/pro", 4) == 0) return;
	(void)w2_resp_add_header(resp, "Cross-Origin-Opener-Policy: same-origin");
	(void)w2_resp_add_header(resp, "Cross-Origin-Embedder-Policy: credentialless");
	(void)w2_resp_add_header(resp, "Cross-Origin-Resource-Policy: same-origin");
}

/* ---- Path, URL, Query, Cookie helpers -------------------------------------------------------- */

bool w2_path_is_safe(const char *path) {
	if (!path || path[0] != '/') return false;
	for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
		if (*p < 0x20 || *p == 0x7f) return false;
		if (*p == '\\') return false;
	}
	return true;
}

int w2_normalize_path(const char *path, char *out, size_t cap) {
	if (!path || path[0] != '/' || !out || cap < 2) return -1;
	size_t len = strlen(path);
	bool trailing_slash = (len > 1 && path[len - 1] == '/');
	size_t o = 0;
	const char *p = path;
	while (*p && *p != '?') {
		while (*p == '/') p++;
		if (!*p || *p == '?') break;
		const char *s = p;
		while (*p && *p != '/' && *p != '?') p++;
		size_t slen = (size_t)(p - s);
		if (slen == 1 && s[0] == '.') continue;
		if (slen == 2 && s[0] == '.' && s[1] == '.') return -1;
		if (o + 1 + slen >= cap) return -1;
		out[o++] = '/';
		memcpy(out + o, s, slen);
		o += slen;
	}
	if (o == 0) {
		out[o++] = '/';
	} else if (trailing_slash && o + 1 < cap) {
		out[o++] = '/';
	}
	out[o] = '\0';
	return 0;
}

static int hex_val(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

int w2_url_decode(const char *in, size_t in_len, char *out, size_t cap) {
	if (!out || cap == 0) return -1;
	if (!in) {
		out[0] = '\0';
		return 0;
	}
	size_t o = 0;
	for (size_t i = 0; i < in_len; i++) {
		char c = in[i];
		if (c == '+') {
			c = ' ';
		} else if (c == '%' && i + 2 < in_len) {
			int hi = hex_val(in[i + 1]);
			int lo = hex_val(in[i + 2]);
			if (hi >= 0 && lo >= 0) {
				unsigned char b = (unsigned char)((hi << 4) | lo);
				if (b == 0) return -1;
				c = (char)b;
				i += 2;
			}
		}
		if (o + 1 >= cap) return -1;
		out[o++] = c;
	}
	out[o] = '\0';
	return 0;
}

void w2_url_encode(const char *in, w2_buf *out) {
	static const char hex[] = "0123456789ABCDEF";
	if (!in || !out) return;
	for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
		if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
		    *p == '-' || *p == '_' || *p == '.' || *p == '~') {
			w2_buf_append_char(out, (char)*p);
		} else {
			w2_buf_append_char(out, '%');
			w2_buf_append_char(out, hex[(*p >> 4) & 0x0f]);
			w2_buf_append_char(out, hex[*p & 0x0f]);
		}
	}
}

bool w2_query_get(const char *query, const char *key, char *out, size_t cap) {
	if (!query || !*query || !key || !out || cap == 0) return false;
	size_t klen = strlen(key);
	const char *p = query;
	if (*p == '?') p++;
	while (*p) {
		const char *amp = strchr(p, '&');
		size_t plen = amp ? (size_t)(amp - p) : strlen(p);
		const char *eq = memchr(p, '=', plen);
		size_t nlen = eq ? (size_t)(eq - p) : plen;
		char dec_k[128];
		if (nlen < sizeof(dec_k) && w2_url_decode(p, nlen, dec_k, sizeof(dec_k)) == 0 &&
		    strlen(dec_k) == klen && strcmp(dec_k, key) == 0) {
			if (!eq) {
				out[0] = '\0';
				return true;
			}
			size_t vlen = plen - nlen - 1;
			return w2_url_decode(eq + 1, vlen, out, cap) == 0;
		}
		if (!amp) break;
		p = amp + 1;
	}
	return false;
}

bool w2_cookie_get(const hw_app_http_req *req, const char *name, char *out, size_t cap) {
	if (!req || !name || !out || cap == 0) return false;
	const char *cookie = w2_req_header(req, "Cookie");
	if (!cookie || !*cookie) return false;
	size_t nlen = strlen(name);
	const char *p = cookie;
	while (*p) {
		while (*p == ' ' || *p == ';') p++;
		if (!*p) break;
		const char *semi = strchr(p, ';');
		size_t plen = semi ? (size_t)(semi - p) : strlen(p);
		const char *eq = memchr(p, '=', plen);
		if (eq) {
			size_t klen = (size_t)(eq - p);
			while (klen > 0 && p[klen - 1] == ' ') klen--;
			if (klen == nlen && strncmp(p, name, klen) == 0) {
				const char *v = eq + 1;
				size_t vlen = plen - (size_t)(v - p);
				while (vlen > 0 && v[vlen - 1] == ' ') vlen--;
				return w2_url_decode(v, vlen, out, cap) == 0;
			}
		}
		if (!semi) break;
		p = semi + 1;
	}
	return false;
}

static const uint8_t *find_mem(const uint8_t *hay, size_t hlen, const uint8_t *needle, size_t nlen) {
	if (nlen == 0 || nlen > hlen) return NULL;
	for (size_t i = 0; i + nlen <= hlen; i++) {
		if (memcmp(hay + i, needle, nlen) == 0) return hay + i;
	}
	return NULL;
}

bool w2_form_get(const uint8_t *body, size_t body_len, const char *ctype, const char *key, char *out, size_t cap) {
	if (!body || body_len == 0 || !key || !out || cap == 0) return false;
	if (!ctype || strstr(ctype, "application/x-www-form-urlencoded")) {
		char *q = malloc(body_len + 1);
		if (!q) return false;
		memcpy(q, body, body_len);
		q[body_len] = '\0';
		bool ok = w2_query_get(q, key, out, cap);
		free(q);
		return ok;
	}
	const char *bpos = strstr(ctype, "boundary=");
	if (!bpos) return false;
	bpos += 9;
	char boundary[128];
	size_t bl = 0;
	if (*bpos == '"') {
		bpos++;
		while (*bpos && *bpos != '"' && bl + 1 < sizeof(boundary)) boundary[bl++] = *bpos++;
	} else {
		while (*bpos && *bpos != ';' && *bpos != ' ' && *bpos != '\r' && bl + 1 < sizeof(boundary)) {
			boundary[bl++] = *bpos++;
		}
	}
	boundary[bl] = '\0';
	if (bl == 0) return false;

	char needle_name[160];
	snprintf(needle_name, sizeof(needle_name), "name=\"%s\"", key);
	const uint8_t *pos = body;
	const uint8_t *end = body + body_len;
	while (pos < end) {
		const uint8_t *bmatch = find_mem(pos, (size_t)(end - pos), (const uint8_t *)boundary, bl);
		if (!bmatch) break;
		pos = bmatch + bl;
		if (pos + 2 <= end && pos[0] == '-' && pos[1] == '-') break;
		if (pos + 2 <= end && pos[0] == '\r' && pos[1] == '\n') pos += 2;
		const uint8_t *hdr_end = find_mem(pos, (size_t)(end - pos), (const uint8_t *)"\r\n\r\n", 4);
		if (!hdr_end) break;
		const uint8_t *val_start = hdr_end + 4;
		const uint8_t *next_b = find_mem(val_start, (size_t)(end - val_start), (const uint8_t *)boundary, bl);
		if (!next_b) break;
		/* Strip trailing "\r\n--" before boundary. */
		const uint8_t *val_end = next_b;
		if (val_end >= val_start + 2 && val_end[-2] == '-' && val_end[-1] == '-') val_end -= 2;
		if (val_end >= val_start + 2 && val_end[-2] == '\r' && val_end[-1] == '\n') val_end -= 2;
		if (find_mem(pos, (size_t)(hdr_end - pos), (const uint8_t *)needle_name, strlen(needle_name))) {
			size_t vlen = (size_t)(val_end - val_start);
			if (vlen >= cap) vlen = cap - 1;
			memcpy(out, val_start, vlen);
			out[vlen] = '\0';
			return true;
		}
		pos = next_b;
	}
	return false;
}

/* ---- Minimal strict JSON parser -------------------------------------------------------------- */

typedef struct json_scanner {
	const char *p;
	const char *end;
	int depth;
} json_scanner;

static void skip_ws(json_scanner *sc) {
	while (sc->p < sc->end && (*sc->p == ' ' || *sc->p == '\t' || *sc->p == '\r' || *sc->p == '\n')) sc->p++;
}

static bool scan_string(json_scanner *sc, char *out, size_t cap) {
	if (sc->p >= sc->end || *sc->p != '"') return false;
	sc->p++;
	size_t o = 0;
	while (sc->p < sc->end) {
		unsigned char c = (unsigned char)*sc->p++;
		if (c == '"') {
			if (out && cap > 0) out[o < cap ? o : cap - 1] = '\0';
			return true;
		}
		if (c < 0x20) return false;
		if (c == '\\') {
			if (sc->p >= sc->end) return false;
			char esc = *sc->p++;
			char decoded = esc;
			switch (esc) {
			case '"':
			case '\\':
			case '/':
				decoded = esc;
				break;
			case 'b':
				decoded = '\b';
				break;
			case 'f':
				decoded = '\f';
				break;
			case 'n':
				decoded = '\n';
				break;
			case 'r':
				decoded = '\r';
				break;
			case 't':
				decoded = '\t';
				break;
			case 'u':
				if (sc->p + 4 > sc->end) return false;
				unsigned cp = 0;
				for (int i = 0; i < 4; i++) {
					int hv = hex_val(sc->p[i]);
					if (hv < 0) return false;
					cp = (cp << 4) | (unsigned)hv;
				}
				sc->p += 4;
				decoded = (cp >= 0x20 && cp < 0x7f) ? (char)cp : '?';
				break;
			default:
				return false;
			}
			if (out && o + 1 < cap) out[o++] = decoded;
		} else {
			if (out && o + 1 < cap) out[o++] = (char)c;
		}
	}
	return false;
}

static bool scan_value(json_scanner *sc);

static bool scan_number(json_scanner *sc) {
	const char *start = sc->p;
	if (sc->p < sc->end && *sc->p == '-') sc->p++;
	if (sc->p >= sc->end) return false;
	if (*sc->p == '0') {
		sc->p++;
	} else if (*sc->p >= '1' && *sc->p <= '9') {
		while (sc->p < sc->end && *sc->p >= '0' && *sc->p <= '9') sc->p++;
	} else {
		return false;
	}
	if (sc->p < sc->end && *sc->p == '.') {
		sc->p++;
		if (sc->p >= sc->end || *sc->p < '0' || *sc->p > '9') return false;
		while (sc->p < sc->end && *sc->p >= '0' && *sc->p <= '9') sc->p++;
	}
	if (sc->p < sc->end && (*sc->p == 'e' || *sc->p == 'E')) {
		sc->p++;
		if (sc->p < sc->end && (*sc->p == '+' || *sc->p == '-')) sc->p++;
		if (sc->p >= sc->end || *sc->p < '0' || *sc->p > '9') return false;
		while (sc->p < sc->end && *sc->p >= '0' && *sc->p <= '9') sc->p++;
	}
	return sc->p > start;
}

static bool scan_value(json_scanner *sc) {
	skip_ws(sc);
	if (sc->p >= sc->end) return false;
	if (sc->depth > 32) return false;
	char c = *sc->p;
	if (c == '"') return scan_string(sc, NULL, 0);
	if (c == '{') {
		sc->depth++;
		sc->p++;
		skip_ws(sc);
		if (sc->p < sc->end && *sc->p == '}') {
			sc->p++;
			sc->depth--;
			return true;
		}
		for (;;) {
			skip_ws(sc);
			if (!scan_string(sc, NULL, 0)) return false;
			skip_ws(sc);
			if (sc->p >= sc->end || *sc->p != ':') return false;
			sc->p++;
			if (!scan_value(sc)) return false;
			skip_ws(sc);
			if (sc->p >= sc->end) return false;
			if (*sc->p == '}') {
				sc->p++;
				sc->depth--;
				return true;
			}
			if (*sc->p != ',') return false;
			sc->p++;
		}
	}
	if (c == '[') {
		sc->depth++;
		sc->p++;
		skip_ws(sc);
		if (sc->p < sc->end && *sc->p == ']') {
			sc->p++;
			sc->depth--;
			return true;
		}
		for (;;) {
			if (!scan_value(sc)) return false;
			skip_ws(sc);
			if (sc->p >= sc->end) return false;
			if (*sc->p == ']') {
				sc->p++;
				sc->depth--;
				return true;
			}
			if (*sc->p != ',') return false;
			sc->p++;
		}
	}
	if (sc->p + 4 <= sc->end && memcmp(sc->p, "true", 4) == 0) {
		sc->p += 4;
		return true;
	}
	if (sc->p + 5 <= sc->end && memcmp(sc->p, "false", 5) == 0) {
		sc->p += 5;
		return true;
	}
	if (sc->p + 4 <= sc->end && memcmp(sc->p, "null", 4) == 0) {
		sc->p += 4;
		return true;
	}
	return scan_number(sc);
}

bool w2_json_validate(const uint8_t *data, size_t len) {
	if (!data || len == 0) return false;
	json_scanner sc = {(const char *)data, (const char *)data + len, 0};
	if (!scan_value(&sc)) return false;
	skip_ws(&sc);
	return sc.p == sc.end;
}

static bool find_top_json_field(const uint8_t *data, size_t len, const char *key,
                                const char **val_start, const char **val_end) {
	if (!data || len == 0 || !key) return false;
	json_scanner sc = {(const char *)data, (const char *)data + len, 0};
	skip_ws(&sc);
	if (sc.p >= sc.end || *sc.p != '{') return false;
	sc.p++;
	skip_ws(&sc);
	if (sc.p < sc.end && *sc.p == '}') return false;
	for (;;) {
		skip_ws(&sc);
		char kbuf[128];
		if (!scan_string(&sc, kbuf, sizeof(kbuf))) return false;
		skip_ws(&sc);
		if (sc.p >= sc.end || *sc.p != ':') return false;
		sc.p++;
		skip_ws(&sc);
		const char *vs = sc.p;
		if (!scan_value(&sc)) return false;
		const char *ve = sc.p;
		if (strcmp(kbuf, key) == 0) {
			*val_start = vs;
			*val_end = ve;
			return true;
		}
		skip_ws(&sc);
		if (sc.p >= sc.end) return false;
		if (*sc.p == '}') return false;
		if (*sc.p != ',') return false;
		sc.p++;
	}
}

int w2_json_get_str(const uint8_t *data, size_t len, const char *key, char *out, size_t cap) {
	if (!out || cap == 0) return -1;
	const char *vs = NULL, *ve = NULL;
	if (!find_top_json_field(data, len, key, &vs, &ve)) return 0;
	if (*vs != '"') return -1;
	json_scanner sc = {vs, ve, 0};
	return scan_string(&sc, out, cap) ? 1 : -1;
}

int w2_json_get_int64(const uint8_t *data, size_t len, const char *key, int64_t *out) {
	if (!out) return -1;
	const char *vs = NULL, *ve = NULL;
	if (!find_top_json_field(data, len, key, &vs, &ve)) return 0;
	if (*vs != '-' && (*vs < '0' || *vs > '9')) return -1;
	char buf[64];
	size_t n = (size_t)(ve - vs);
	if (n >= sizeof(buf)) return -1;
	memcpy(buf, vs, n);
	buf[n] = '\0';
	char *endp = NULL;
	errno = 0;
	long long v = strtoll(buf, &endp, 10);
	if (errno != 0 || !endp || *endp != '\0') return -1;
	*out = (int64_t)v;
	return 1;
}

int w2_json_get_bool(const uint8_t *data, size_t len, const char *key, bool *out) {
	if (!out) return -1;
	const char *vs = NULL, *ve = NULL;
	if (!find_top_json_field(data, len, key, &vs, &ve)) return 0;
	size_t n = (size_t)(ve - vs);
	if (n == 4 && memcmp(vs, "true", 4) == 0) {
		*out = true;
		return 1;
	}
	if (n == 5 && memcmp(vs, "false", 5) == 0) {
		*out = false;
		return 1;
	}
	return -1;
}

int w2_json_get_raw(const uint8_t *data, size_t len, const char *key, char *out, size_t cap) {
	if (!out || cap == 0) return -1;
	const char *vs = NULL, *ve = NULL;
	if (!find_top_json_field(data, len, key, &vs, &ve)) return 0;
	size_t n = (size_t)(ve - vs);
	if (n >= cap) return -1;
	memcpy(out, vs, n);
	out[n] = '\0';
	return 1;
}

/* ---- Crypto helpers -------------------------------------------------------------------------- */

int w2_random_bytes(uint8_t *out, size_t len) {
	if (!out && len > 0) return -1;
	if (len == 0) return 0;
	return RAND_bytes(out, (int)len) == 1 ? 0 : -1;
}

int w2_random_hex(size_t nbytes, char *out, size_t cap) {
	static const char hex[] = "0123456789abcdef";
	if (!out || cap < nbytes * 2 + 1 || nbytes > 64) return -1;
	uint8_t buf[64];
	if (w2_random_bytes(buf, nbytes) != 0) return -1;
	for (size_t i = 0; i < nbytes; i++) {
		out[i * 2] = hex[(buf[i] >> 4) & 0x0f];
		out[i * 2 + 1] = hex[buf[i] & 0x0f];
	}
	out[nbytes * 2] = '\0';
	return 0;
}

int w2_sha256(const void *data, size_t len, uint8_t out[32]) {
	return SHA256((const unsigned char *)data, len, out) ? 0 : -1;
}

int w2_hmac_sha256(const char *key, const void *data, size_t len, uint8_t out[32]) {
	if (!key) return -1;
	unsigned int dlen = 0;
	if (!HMAC(EVP_sha256(), key, (int)strlen(key), (const unsigned char *)data, len, out, &dlen) ||
	    dlen != 32) {
		return -1;
	}
	return 0;
}

static int b64_encode_alphabet(const uint8_t *in, size_t len, char *out, size_t cap, const char *alpha, bool pad) {
	size_t need = ((len + 2) / 3) * 4 + 1;
	if (!out || cap < need) return -1;
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		uint32_t v = (uint32_t)in[i] << 16;
		size_t rem = len - i;
		if (rem > 1) v |= (uint32_t)in[i + 1] << 8;
		if (rem > 2) v |= (uint32_t)in[i + 2];
		out[o++] = alpha[(v >> 18) & 63U];
		out[o++] = alpha[(v >> 12) & 63U];
		if (rem > 1) out[o++] = alpha[(v >> 6) & 63U];
		else if (pad) out[o++] = '=';
		if (rem > 2) out[o++] = alpha[v & 63U];
		else if (pad) out[o++] = '=';
	}
	out[o] = '\0';
	return (int)o;
}

static int b64_char_val(unsigned char c, bool url) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (!url && c == '+') return 62;
	if (!url && c == '/') return 63;
	if (url && c == '-') return 62;
	if (url && c == '_') return 63;
	return -1;
}

static int b64_decode_impl(const char *in, size_t len, uint8_t *out, size_t cap, size_t *out_len, bool url) {
	if (!in || !out || !out_len) return -1;
	while (len > 0 && in[len - 1] == '=') len--;
	if (len % 4 == 1) return -1;
	size_t o = 0;
	uint32_t acc = 0;
	int bits = 0;
	for (size_t i = 0; i < len; i++) {
		int v = b64_char_val((unsigned char)in[i], url);
		if (v < 0) return -1;
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (o >= cap) return -1;
			out[o++] = (uint8_t)((acc >> bits) & 0xffU);
		}
	}
	*out_len = o;
	return 0;
}

int w2_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
	static const char std_alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	return b64_encode_alphabet(in, len, out, cap, std_alpha, true);
}

int w2_base64_decode(const char *in, size_t len, uint8_t *out, size_t cap, size_t *out_len) {
	return b64_decode_impl(in, len, out, cap, out_len, false);
}

int w2_base64url_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
	static const char url_alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	return b64_encode_alphabet(in, len, out, cap, url_alpha, false);
}

int w2_base64url_decode(const char *in, size_t len, uint8_t *out, size_t cap, size_t *out_len) {
	return b64_decode_impl(in, len, out, cap, out_len, true);
}

bool w2_ct_equal(const void *a, size_t alen, const void *b, size_t blen) {
	if (!a || !b || alen != blen) return false;
	return CRYPTO_memcmp(a, b, alen) == 0;
}

int w2_cloak_encrypt(const char *plaintext, size_t plen, char *eckey_b64_out, size_t key_cap,
                     char *cipher_b64_out, size_t cipher_cap) {
	if (!plaintext || !eckey_b64_out || !cipher_b64_out) return -1;
	uint8_t combined[48]; /* iv(16) || key(32) */
	if (w2_random_bytes(combined, sizeof(combined)) != 0) return -1;
	if (w2_base64_encode(combined, sizeof(combined), eckey_b64_out, key_cap) < 0) {
		OPENSSL_cleanse(combined, sizeof(combined));
		return -1;
	}

	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
	if (!ctx) {
		OPENSSL_cleanse(combined, sizeof(combined));
		return -1;
	}
	size_t max_ct = plen + 32;
	uint8_t *ct = malloc(max_ct);
	if (!ct) {
		EVP_CIPHER_CTX_free(ctx);
		OPENSSL_cleanse(combined, sizeof(combined));
		return -1;
	}
	int len1 = 0, len2 = 0;
	int ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, combined + 16, combined) == 1 &&
	         EVP_EncryptUpdate(ctx, ct, &len1, (const unsigned char *)plaintext, (int)plen) == 1 &&
	         EVP_EncryptFinal_ex(ctx, ct + len1, &len2) == 1;
	EVP_CIPHER_CTX_free(ctx);
	OPENSSL_cleanse(combined, sizeof(combined));
	if (!ok) {
		free(ct);
		return -1;
	}
	int enc_rc = w2_base64_encode(ct, (size_t)(len1 + len2), cipher_b64_out, cipher_cap);
	free(ct);
	return enc_rc < 0 ? -1 : 0;
}

int w2_scrypt_hash(const char *password, char *out, size_t cap) {
	static const char hex[] = "0123456789abcdef";
	if (!password || !out || cap < 162) return -1;
	char salt_hex[33];
	if (w2_random_hex(16, salt_hex, sizeof(salt_hex)) != 0) return -1;
	uint8_t dk[64];
	if (EVP_PBE_scrypt(password, strlen(password), (const unsigned char *)salt_hex, 32,
	                   16384, 8, 1, 32ULL * 1024ULL * 1024ULL, dk, sizeof(dk)) != 1) {
		return -1;
	}
	memcpy(out, salt_hex, 32);
	out[32] = ':';
	for (size_t i = 0; i < 64; i++) {
		out[33 + i * 2] = hex[(dk[i] >> 4) & 0x0f];
		out[33 + i * 2 + 1] = hex[dk[i] & 0x0f];
	}
	out[33 + 128] = '\0';
	OPENSSL_cleanse(dk, sizeof(dk));
	return 0;
}

bool w2_scrypt_verify(const char *password, const char *stored_hash) {
	if (!password || !stored_hash) return false;
	const char *colon = strchr(stored_hash, ':');
	if (!colon) return false;
	size_t salt_len = (size_t)(colon - stored_hash);
	const char *hex_key = colon + 1;
	size_t hlen = strlen(hex_key);
	if (salt_len == 0 || hlen == 0 || (hlen % 2) != 0 || hlen > 256) return false;
	size_t dk_len = hlen / 2;
	uint8_t expected[128], actual[128];
	for (size_t i = 0; i < dk_len; i++) {
		int hi = hex_val(hex_key[i * 2]);
		int lo = hex_val(hex_key[i * 2 + 1]);
		if (hi < 0 || lo < 0) return false;
		expected[i] = (uint8_t)((hi << 4) | lo);
	}
	if (EVP_PBE_scrypt(password, strlen(password), (const unsigned char *)stored_hash, salt_len,
	                   16384, 8, 1, 32ULL * 1024ULL * 1024ULL, actual, dk_len) != 1) {
		return false;
	}
	bool match = w2_ct_equal(expected, dk_len, actual, dk_len);
	OPENSSL_cleanse(actual, sizeof(actual));
	return match;
}

/* ---- Postgres helpers ------------------------------------------------------------------------ */

typedef void w2_pq_conn;
typedef void w2_pq_res;

#define W2_PG_CONN_OK      0
#define W2_PG_RES_CMD_OK   1
#define W2_PG_RES_TUPLES   2
#define W2_PG_MAX_POOL_CAP 32

typedef struct w2_pg_pool_impl {
	void *dl;
	w2_pq_conn *(*connectdb)(const char *conninfo);
	int (*status)(const w2_pq_conn *c);
	w2_pq_res *(*exec_params)(w2_pq_conn *c, const char *command, int nParams, const unsigned int *paramTypes,
	                          const char *const *paramValues, const int *paramLengths, const int *paramFormats,
	                          int resultFormat);
	int (*result_status)(const w2_pq_res *res);
	int (*ntuples)(const w2_pq_res *res);
	int (*nfields)(const w2_pq_res *res);
	char *(*getvalue)(const w2_pq_res *res, int tup_num, int field_num);
	int (*getisnull)(const w2_pq_res *res, int tup_num, int field_num);
	void (*clear)(w2_pq_res *res);
	void (*finish)(w2_pq_conn *c);
	char *(*error_msg)(const w2_pq_conn *c);

	char dsn[1024];
	pthread_mutex_t mu;
	w2_pq_conn *idle[W2_PG_MAX_POOL_CAP];
	size_t idle_count;
	size_t active_count;
	size_t max_conns;
} w2_pg_pool_impl;

static int load_pq_sym(void *dl, const char *sym, void *dst) {
	void *p = dlsym(dl, sym);
	if (!p) return -1;
	memcpy(dst, &p, sizeof(p));
	return 0;
}

static w2_pq_conn *w2_pg_acquire(w2_pg_pool_impl *pg) {
	pthread_mutex_lock(&pg->mu);
	while (pg->idle_count > 0) {
		w2_pq_conn *c = pg->idle[--pg->idle_count];
		if (c && pg->status(c) == W2_PG_CONN_OK) {
			pg->active_count++;
			pthread_mutex_unlock(&pg->mu);
			return c;
		}
		if (c) pg->finish(c);
	}
	if (pg->active_count >= pg->max_conns) {
		pthread_mutex_unlock(&pg->mu);
		return NULL;
	}
	pg->active_count++;
	pthread_mutex_unlock(&pg->mu);

	w2_pq_conn *c = pg->connectdb(pg->dsn);
	if (!c || pg->status(c) != W2_PG_CONN_OK) {
		if (c) pg->finish(c);
		pthread_mutex_lock(&pg->mu);
		if (pg->active_count > 0) pg->active_count--;
		pthread_mutex_unlock(&pg->mu);
		return NULL;
	}
	return c;
}

static void w2_pg_release(w2_pg_pool_impl *pg, w2_pq_conn *c) {
	if (!c) return;
	int healthy = (pg->status(c) == W2_PG_CONN_OK);
	pthread_mutex_lock(&pg->mu);
	if (pg->active_count > 0) pg->active_count--;
	if (healthy && pg->idle_count < pg->max_conns && pg->idle_count < W2_PG_MAX_POOL_CAP) {
		pg->idle[pg->idle_count++] = c;
		pthread_mutex_unlock(&pg->mu);
		return;
	}
	pthread_mutex_unlock(&pg->mu);
	pg->finish(c);
}

static int w2_pool_exec_params(void *impl, const char *sql, int nparams, const char *const *params,
                               hw_app_pg_result *out) {
	w2_pg_pool_impl *pg = impl;
	if (!pg || !sql || !out) return -1;
	memset(out, 0, sizeof(*out));
	w2_pq_conn *c = w2_pg_acquire(pg);
	if (!c) {
		snprintf(out->err, sizeof(out->err), "postgres pool exhausted or connect failed");
		return -1;
	}
	w2_pq_res *res = pg->exec_params(c, sql, nparams, NULL, params, NULL, NULL, 0);
	if (!res) {
		const char *em = pg->error_msg(c);
		snprintf(out->err, sizeof(out->err), "%s", em ? em : "PQexecParams failed");
		w2_pg_release(pg, c);
		return -1;
	}
	int st = pg->result_status(res);
	if (st != W2_PG_RES_CMD_OK && st != W2_PG_RES_TUPLES) {
		const char *em = pg->error_msg(c);
		snprintf(out->err, sizeof(out->err), "%s", em ? em : "postgres query failed");
		pg->clear(res);
		w2_pg_release(pg, c);
		return -1;
	}
	int nrows = pg->ntuples(res);
	int ncols = pg->nfields(res);
	if (nrows > 0 && ncols > 0) {
		out->rows = calloc((size_t)nrows, sizeof(*out->rows));
		if (!out->rows) {
			pg->clear(res);
			w2_pg_release(pg, c);
			return -1;
		}
		out->row_count = (size_t)nrows;
		out->col_count = (size_t)ncols;
		for (int r = 0; r < nrows; r++) {
			out->rows[r].cols = calloc((size_t)ncols, sizeof(char *));
			out->rows[r].col_count = (size_t)ncols;
			if (!out->rows[r].cols) continue;
			for (int col = 0; col < ncols; col++) {
				if (pg->getisnull(res, r, col)) {
					out->rows[r].cols[col] = NULL;
				} else {
					const char *v = pg->getvalue(res, r, col);
					size_t vl = v ? strlen(v) : 0;
					char *cp = calloc(vl + 1, 1);
					if (cp && v) memcpy(cp, v, vl + 1);
					out->rows[r].cols[col] = cp;
				}
			}
		}
	}
	pg->clear(res);
	w2_pg_release(pg, c);
	return 0;
}

static void w2_pool_stats(void *impl, size_t *active_out, size_t *idle_out, size_t *max_out) {
	w2_pg_pool_impl *pg = impl;
	if (!pg) return;
	pthread_mutex_lock(&pg->mu);
	if (active_out) *active_out = pg->active_count;
	if (idle_out) *idle_out = pg->idle_count;
	if (max_out) *max_out = pg->max_conns;
	pthread_mutex_unlock(&pg->mu);
}

static void w2_pool_destroy(void *impl) {
	w2_pg_pool_impl *pg = impl;
	if (!pg) return;
	pthread_mutex_lock(&pg->mu);
	for (size_t i = 0; i < pg->idle_count; i++) {
		if (pg->idle[i]) pg->finish(pg->idle[i]);
	}
	pg->idle_count = 0;
	pthread_mutex_unlock(&pg->mu);
	pthread_mutex_destroy(&pg->mu);
	if (pg->dl) dlclose(pg->dl);
	free(pg);
}

static const hw_app_pg_ops K_W2_PG_OPS = {
    .exec_params = w2_pool_exec_params,
    .stats = w2_pool_stats,
    .destroy = w2_pool_destroy,
};

hw_app_pg_pool *w2_pg_pool_new(const char *dsn, size_t max_conns) {
	if (!dsn || !dsn[0]) return NULL;
	static const char *const libs[] = {"libpq.so.5", "libpq.so"};
	void *dl = NULL;
	for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) {
		dl = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
		if (dl) break;
	}
	if (!dl) return NULL;
	w2_pg_pool_impl *pg = calloc(1, sizeof(*pg));
	hw_app_pg_pool *pool = calloc(1, sizeof(*pool));
	if (!pg || !pool) {
		free(pg);
		free(pool);
		dlclose(dl);
		return NULL;
	}
	pg->dl = dl;
	if (load_pq_sym(dl, "PQconnectdb", &pg->connectdb) != 0 || load_pq_sym(dl, "PQstatus", &pg->status) != 0 ||
	    load_pq_sym(dl, "PQexecParams", &pg->exec_params) != 0 ||
	    load_pq_sym(dl, "PQresultStatus", &pg->result_status) != 0 || load_pq_sym(dl, "PQntuples", &pg->ntuples) != 0 ||
	    load_pq_sym(dl, "PQnfields", &pg->nfields) != 0 || load_pq_sym(dl, "PQgetvalue", &pg->getvalue) != 0 ||
	    load_pq_sym(dl, "PQgetisnull", &pg->getisnull) != 0 || load_pq_sym(dl, "PQclear", &pg->clear) != 0 ||
	    load_pq_sym(dl, "PQfinish", &pg->finish) != 0 || load_pq_sym(dl, "PQerrorMessage", &pg->error_msg) != 0) {
		free(pg);
		free(pool);
		dlclose(dl);
		return NULL;
	}
	snprintf(pg->dsn, sizeof(pg->dsn), "%s", dsn);
	pthread_mutex_init(&pg->mu, NULL);
	pg->max_conns = (max_conns > 0 && max_conns <= W2_PG_MAX_POOL_CAP) ? max_conns : 8;
	pool->impl = pg;
	pool->ops = &K_W2_PG_OPS;
	pool->owns_impl = 1;
	return pool;
}

void w2_pg_pool_free(hw_app_pg_pool *p) {
	if (!p) return;
	if (p->impl) w2_pool_destroy(p->impl);
	free(p);
}

int w2_pg_exec(const w2_ctx *ctx, const char *sql, int nparams, const char *const *params, hw_app_pg_result *out) {
	if (!out) return -1;
	memset(out, 0, sizeof(*out));
	if (!ctx || !ctx->pg || !ctx->pg->ops || !ctx->pg->ops->exec_params) {
		snprintf(out->err, sizeof(out->err), "postgres unavailable");
		return -1;
	}
	return ctx->pg->ops->exec_params(ctx->pg->impl, sql, nparams, params, out);
}

void w2_pg_free(hw_app_pg_result *res) {
	if (!res || !res->rows) return;
	for (size_t r = 0; r < res->row_count; r++) {
		if (res->rows[r].cols) {
			for (size_t c = 0; c < res->rows[r].col_count; c++) {
				free(res->rows[r].cols[c]);
			}
			free(res->rows[r].cols);
		}
	}
	free(res->rows);
	res->rows = NULL;
	res->row_count = 0;
	res->col_count = 0;
}

const char *w2_pg_val(const hw_app_pg_result *res, size_t row, size_t col) {
	if (!res || row >= res->row_count || !res->rows[row].cols || col >= res->rows[row].col_count) return NULL;
	return res->rows[row].cols[col];
}
