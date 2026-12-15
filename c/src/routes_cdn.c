// routes_cdn.c - Static dist/, Theatre CDN (/cdn/*, /theatre/*), huRouter asset/image/bootstrap,
//                estrogen-private SW, /cdn/html5/fg/* proxy/static, and /cdn/html5/fg/socket WS.
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <openssl/ssl.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define W2_MAX_STATIC_BYTES (64U * 1024U * 1024U)

/* ---- MIME & pre-compressed Unity/Theatre header rules ---------------------------------------- */

static bool ends_with_ci(const char *s, const char *suf) {
	size_t sl = strlen(s);
	size_t fl = strlen(suf);
	return sl >= fl && strcasecmp(s + sl - fl, suf) == 0;
}

const char *w2_mime_for_path(const char *path, const char **content_encoding_out) {
	if (content_encoding_out) *content_encoding_out = NULL;
	if (!path) return "application/octet-stream";

	static const struct {
		const char *suffix;
		const char *mime;
		const char *enc;
	} precomp[] = {
	    {".js.br", "application/javascript; charset=utf-8", "br"},
	    {".wasm.br", "application/wasm", "br"},
	    {".symbols.json.br", "application/json; charset=utf-8", "br"},
	    {".json.br", "application/json; charset=utf-8", "br"},
	    {".data.br", "application/octet-stream", "br"},
	    {".html.br", "text/html; charset=utf-8", "br"},
	    {".htm.br", "text/html; charset=utf-8", "br"},
	    {".css.br", "text/css; charset=utf-8", "br"},
	    {".svg.br", "image/svg+xml", "br"},
	    {".js.gz", "application/javascript; charset=utf-8", "gzip"},
	    {".wasm.gz", "application/wasm", "gzip"},
	    {".symbols.json.gz", "application/json; charset=utf-8", "gzip"},
	    {".json.gz", "application/json; charset=utf-8", "gzip"},
	    {".data.gz", "application/octet-stream", "gzip"},
	    {".html.gz", "text/html; charset=utf-8", "gzip"},
	    {".htm.gz", "text/html; charset=utf-8", "gzip"},
	    {".css.gz", "text/css; charset=utf-8", "gzip"},
	    {".svg.gz", "image/svg+xml", "gzip"},
	};
	for (size_t i = 0; i < sizeof(precomp) / sizeof(precomp[0]); i++) {
		if (ends_with_ci(path, precomp[i].suffix)) {
			if (content_encoding_out) *content_encoding_out = precomp[i].enc;
			return precomp[i].mime;
		}
	}
	if (ends_with_ci(path, ".br")) {
		if (content_encoding_out) *content_encoding_out = "br";
		return "application/octet-stream";
	}
	if (ends_with_ci(path, ".unityweb")) {
		if (strstr(path, "wasm")) return "application/wasm";
		if (strstr(path, "framework") || ends_with_ci(path, ".js.unityweb")) {
			return "application/javascript; charset=utf-8";
		}
		return "application/octet-stream";
	}

	const char *dot = strrchr(path, '.');
	if (!dot) return "application/octet-stream";
	if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
	if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0 || strcasecmp(dot, ".cjs") == 0) {
		return "application/javascript; charset=utf-8";
	}
	if (strcasecmp(dot, ".css") == 0) return "text/css; charset=utf-8";
	if (strcasecmp(dot, ".json") == 0 || strcasecmp(dot, ".map") == 0) return "application/json; charset=utf-8";
	if (strcasecmp(dot, ".wasm") == 0) return "application/wasm";
	if (strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
	if (strcasecmp(dot, ".png") == 0) return "image/png";
	if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
	if (strcasecmp(dot, ".gif") == 0) return "image/gif";
	if (strcasecmp(dot, ".webp") == 0) return "image/webp";
	if (strcasecmp(dot, ".ico") == 0) return "image/x-icon";
	if (strcasecmp(dot, ".woff2") == 0) return "font/woff2";
	if (strcasecmp(dot, ".woff") == 0) return "font/woff";
	if (strcasecmp(dot, ".ttf") == 0) return "font/ttf";
	if (strcasecmp(dot, ".txt") == 0) return "text/plain; charset=utf-8";
	if (strcasecmp(dot, ".xml") == 0) return "application/xml; charset=utf-8";
	if (strcasecmp(dot, ".mp3") == 0) return "audio/mpeg";
	if (strcasecmp(dot, ".ogg") == 0) return "audio/ogg";
	if (strcasecmp(dot, ".wav") == 0) return "audio/wav";
	if (strcasecmp(dot, ".mp4") == 0) return "video/mp4";
	if (strcasecmp(dot, ".swf") == 0) return "application/x-shockwave-flash";
	return "application/octet-stream";
}

static bool has_hidden_segment(const char *rel) {
	const char *p = rel;
	while (*p) {
		while (*p == '/') p++;
		if (!*p) break;
		if (*p == '.') return true;
		while (*p && *p != '/') p++;
	}
	return false;
}

static bool resolve_contained_file(const char *root_dir, const char *rel_path, char *real_out, size_t cap,
                                   struct stat *st_out, bool *is_dir_out) {
	if (is_dir_out) *is_dir_out = false;
	if (!root_dir || !*root_dir || !rel_path) return false;
	char dec[PATH_MAX - 2];
	if (w2_url_decode(rel_path, strlen(rel_path), dec, sizeof(dec)) != 0) return false;
	if (!w2_path_is_safe(dec[0] == '/' ? dec : "/")) return false;
	char norm[PATH_MAX];
	char prefixed[PATH_MAX];
	snprintf(prefixed, sizeof(prefixed), "%s%s", dec[0] == '/' ? "" : "/", dec);
	if (w2_normalize_path(prefixed, norm, sizeof(norm)) != 0) return false;
	if (has_hidden_segment(norm)) return false;

	char real_root[PATH_MAX];
	if (!realpath(root_dir, real_root)) return false;
	size_t rlen = strlen(real_root);

	char candidate[PATH_MAX];
	if (snprintf(candidate, sizeof(candidate), "%s%s", real_root, norm) >= (int)sizeof(candidate)) return false;
	char real_cand[PATH_MAX];
	if (!realpath(candidate, real_cand)) return false;
	if (strncmp(real_cand, real_root, rlen) != 0) return false;
	if (rlen > 1 && real_cand[rlen] != '/' && real_cand[rlen] != '\0') return false;

	struct stat st;
	if (stat(real_cand, &st) != 0) return false;
	if (S_ISDIR(st.st_mode)) {
		if (is_dir_out) *is_dir_out = true;
		char idx_cand[PATH_MAX];
		if (snprintf(idx_cand, sizeof(idx_cand), "%s/index.html", real_cand) >= (int)sizeof(idx_cand)) return false;
		char real_idx[PATH_MAX];
		if (!realpath(idx_cand, real_idx)) return false;
		if (strncmp(real_idx, real_root, rlen) != 0) return false;
		if (stat(real_idx, &st) != 0 || !S_ISREG(st.st_mode)) return false;
		snprintf(real_out, cap, "%s", real_idx);
		*st_out = st;
		return true;
	}
	if (!S_ISREG(st.st_mode)) return false;
	snprintf(real_out, cap, "%s", real_cand);
	*st_out = st;
	return true;
}

static bool parse_byte_range(const char *hdr, uint64_t total, uint64_t *start_out, uint64_t *end_out) {
	if (!hdr || strncasecmp(hdr, "bytes=", 6) != 0 || total == 0) return false;
	const char *spec = hdr + 6;
	if (strchr(spec, ',')) return false;
	const char *dash = strchr(spec, '-');
	if (!dash) return false;
	if (dash == spec) {
		/* Suffix range bytes=-N */
		uint64_t suf = strtoull(dash + 1, NULL, 10);
		if (suf == 0) return false;
		if (suf > total) suf = total;
		*start_out = total - suf;
		*end_out = total - 1;
		return true;
	}
	uint64_t a = strtoull(spec, NULL, 10);
	uint64_t b = (dash[1] != '\0') ? strtoull(dash + 1, NULL, 10) : (total - 1);
	if (a >= total || b < a) return false;
	if (b >= total) b = total - 1;
	*start_out = a;
	*end_out = b;
	return true;
}

int w2_serve_static_file(const char *root_dir, const char *rel_path, const hw_app_http_req *req,
                         hw_app_http_resp *resp, bool try_precompressed, const char *cache_control,
                         bool apply_coop_coep) {
	if (!root_dir || !*root_dir || !rel_path) return 0;

	char real_file[PATH_MAX];
	struct stat st;
	bool is_dir = false;
	bool found = resolve_contained_file(root_dir, rel_path, real_file, sizeof(real_file), &st, &is_dir);

	if (!found && try_precompressed && !w2_req_header(req, "Range")) {
		const char *ae = w2_req_header(req, "Accept-Encoding");
		if (ae && strstr(ae, "br")) {
			char br_rel[PATH_MAX];
			if (snprintf(br_rel, sizeof(br_rel), "%s.br", rel_path) < (int)sizeof(br_rel)) {
				found = resolve_contained_file(root_dir, br_rel, real_file, sizeof(real_file), &st, &is_dir);
			}
		}
		if (!found && ae && strstr(ae, "gzip")) {
			char gz_rel[PATH_MAX];
			if (snprintf(gz_rel, sizeof(gz_rel), "%s.gz", rel_path) < (int)sizeof(gz_rel)) {
				found = resolve_contained_file(root_dir, gz_rel, real_file, sizeof(real_file), &st, &is_dir);
			}
		}
	}
	if (!found) return 0;

	if (is_dir) {
		size_t rlen = strlen(rel_path);
		if (rlen > 0 && rel_path[rlen - 1] != '/' && req->path) {
			char loc[PATH_MAX];
			snprintf(loc, sizeof(loc), "%s/", req->path);
			return w2_resp_redirect(resp, 301, loc), 1;
		}
	}

	if ((uint64_t)st.st_size > W2_MAX_STATIC_BYTES) {
		return w2_resp_error(resp, 413, "Asset too large"), 1;
	}

	if (apply_coop_coep) w2_resp_apply_iso(resp, req ? req->path : NULL);

	const char *enc = NULL;
	const char *mime = w2_mime_for_path(real_file, &enc);
	if (enc) {
		char ehdr[64];
		snprintf(ehdr, sizeof(ehdr), "Content-Encoding: %s", enc);
		(void)w2_resp_add_header(resp, ehdr);
	}
	if (cache_control && *cache_control) {
		char chdr[256];
		snprintf(chdr, sizeof(chdr), "Cache-Control: %s", cache_control);
		(void)w2_resp_add_header(resp, chdr);
	}

	char etag[64];
	snprintf(etag, sizeof(etag), "W/\"%llx-%llx\"", (unsigned long long)st.st_size,
	         (unsigned long long)st.st_mtime);
	char etag_hdr[96];
	snprintf(etag_hdr, sizeof(etag_hdr), "ETag: %s", etag);
	(void)w2_resp_add_header(resp, etag_hdr);
	(void)w2_resp_add_header(resp, "Accept-Ranges: bytes");

	const char *inm = w2_req_header(req, "If-None-Match");
	if (inm && strstr(inm, etag)) {
		return w2_resp_set_bytes(resp, 304, mime, "", 0), 1;
	}

	int fd = open(real_file, O_RDONLY);
	if (fd < 0) return 0;

	uint64_t total = (uint64_t)st.st_size;
	uint64_t start = 0;
	uint64_t end = total > 0 ? total - 1 : 0;
	int status = 200;

	const char *range_hdr = w2_req_header(req, "Range");
	if (range_hdr && !enc) {
		if (!parse_byte_range(range_hdr, total, &start, &end)) {
			close(fd);
			char cr[64];
			snprintf(cr, sizeof(cr), "Content-Range: bytes */%llu", (unsigned long long)total);
			(void)w2_resp_add_header(resp, cr);
			return w2_resp_set_bytes(resp, 416, mime, "", 0), 1;
		}
		status = 206;
		char cr[96];
		snprintf(cr, sizeof(cr), "Content-Range: bytes %llu-%llu/%llu", (unsigned long long)start,
		         (unsigned long long)end, (unsigned long long)total);
		(void)w2_resp_add_header(resp, cr);
	}

	size_t slice_len = (total == 0) ? 0 : (size_t)(end - start + 1);
	if (req && req->method && strcmp(req->method, "HEAD") == 0) {
		close(fd);
		return w2_resp_set_bytes(resp, status, mime, "", 0), 1;
	}

	uint8_t *buf = slice_len > 0 ? malloc(slice_len) : NULL;
	if (slice_len > 0 && !buf) {
		close(fd);
		return w2_resp_error(resp, 500, "Out of memory"), 1;
	}
	if (start > 0 && lseek(fd, (off_t)start, SEEK_SET) < 0) {
		free(buf);
		close(fd);
		return w2_resp_error(resp, 500, "Seek error"), 1;
	}
	size_t got = 0;
	while (got < slice_len) {
		ssize_t r = read(fd, buf + got, slice_len - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	close(fd);
	int rc = w2_resp_set_bytes(resp, status, mime, buf ? (const void *)buf : "", got);
	free(buf);
	return rc == 0 ? 1 : -1;
}

// ---- /cdn/html5/fg/* upstream HTTP/HTTPS proxy -----------------------------------------------

typedef struct parsed_url {
	bool https;
	char host[256];
	char port[16];
	char base_path[512];
} parsed_url;

static bool parse_http_url(const char *url, parsed_url *out) {
	memset(out, 0, sizeof(*out));
	const char *p = NULL;
	if (strncasecmp(url, "https://", 8) == 0) {
		out->https = true;
		p = url + 8;
		snprintf(out->port, sizeof(out->port), "443");
	} else if (strncasecmp(url, "http://", 7) == 0) {
		out->https = false;
		p = url + 7;
		snprintf(out->port, sizeof(out->port), "80");
	} else {
		return false;
	}
	const char *slash = strchr(p, '/');
	const char *host_end = slash ? slash : p + strlen(p);
	const char *colon = memchr(p, ':', (size_t)(host_end - p));
	if (colon) {
		size_t hlen = (size_t)(colon - p);
		size_t plen = (size_t)(host_end - colon - 1);
		if (hlen == 0 || hlen >= sizeof(out->host) || plen == 0 || plen >= sizeof(out->port)) return false;
		memcpy(out->host, p, hlen);
		out->host[hlen] = '\0';
		memcpy(out->port, colon + 1, plen);
		out->port[plen] = '\0';
	} else {
		size_t hlen = (size_t)(host_end - p);
		if (hlen == 0 || hlen >= sizeof(out->host)) return false;
		memcpy(out->host, p, hlen);
		out->host[hlen] = '\0';
	}
	snprintf(out->base_path, sizeof(out->base_path), "%s", slash ? slash : "/");
	return true;
}

static int tcp_connect_timeout(const char *host, const char *port, int timeout_ms) {
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return -1;

	int fd = -1;
	for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0) continue;
		int fl = fcntl(fd, F_GETFL, 0);
		if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
		int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
		if (rc == 0) {
			if (fl >= 0) (void)fcntl(fd, F_SETFL, fl);
			break;
		}
		if (errno == EINPROGRESS) {
			struct pollfd pfd = {.fd = fd, .events = POLLOUT};
			if (poll(&pfd, 1, timeout_ms) > 0) {
				int err = 0;
				socklen_t elen = sizeof(err);
				if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
					if (fl >= 0) (void)fcntl(fd, F_SETFL, fl);
					break;
				}
			}
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	return fd;
}

static int proxy_fg_upstream(const w2_ctx *ctx, const hw_app_http_req *req, const char *sub_path,
                             hw_app_http_resp *resp) {
	parsed_url u;
	if (!parse_http_url(ctx->cfg.fg_upstream, &u)) {
		return w2_resp_error(resp, 502, "Invalid upstream FG URL"), 1;
	}
	int fd = tcp_connect_timeout(u.host, u.port, 5000);
	if (fd < 0) {
		return w2_resp_error(resp, 502, "Unable to connect to FG upstream"), 1;
	}
	struct timeval tv = {.tv_sec = 10, .tv_usec = 0};
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	const char *hdr_host = ctx->cfg.fg_upstream_host[0] ? ctx->cfg.fg_upstream_host : u.host;

	SSL_CTX *sctx = NULL;
	SSL *ssl = NULL;
	if (u.https) {
		sctx = SSL_CTX_new(TLS_client_method());
		if (!sctx) {
			close(fd);
			return w2_resp_error(resp, 502, "TLS context failed"), 1;
		}
		SSL_CTX_set_default_verify_paths(sctx);
		SSL_CTX_set_verify(sctx, SSL_VERIFY_PEER, NULL);
		ssl = SSL_new(sctx);
		if (!ssl) {
			SSL_CTX_free(sctx);
			close(fd);
			return w2_resp_error(resp, 502, "TLS init failed"), 1;
		}
		SSL_set_tlsext_host_name(ssl, hdr_host);
		SSL_set_fd(ssl, fd);
		if (SSL_connect(ssl) != 1) {
			SSL_free(ssl);
			SSL_CTX_free(sctx);
			close(fd);
			return w2_resp_error(resp, 502, "TLS handshake failed"), 1;
		}
	}

	w2_buf req_buf;
	w2_buf_init(&req_buf);
	const char *m = req->method ? req->method : "GET";
	w2_buf_appendf(&req_buf, "%s %s%s%s%s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n",
	               m, u.base_path, sub_path,
	               (req->query && req->query[0]) ? "?" : "",
	               (req->query && req->query[0]) ? req->query : "", hdr_host);
	const char *ae = w2_req_header(req, "Accept-Encoding");
	if (ae) w2_buf_appendf(&req_buf, "Accept-Encoding: %s\r\n", ae);
	const char *rng = w2_req_header(req, "Range");
	if (rng) w2_buf_appendf(&req_buf, "Range: %s\r\n", rng);
	const char *cookie = w2_req_header(req, "Cookie");
	if (cookie) w2_buf_appendf(&req_buf, "Cookie: %s\r\n", cookie);
	const char *auth = w2_req_header(req, "Authorization");
	if (auth) w2_buf_appendf(&req_buf, "Authorization: %s\r\n", auth);
	const char *ua = w2_req_header(req, "User-Agent");
	if (ua) w2_buf_appendf(&req_buf, "User-Agent: %s\r\n", ua);
	if (req->client_ip && req->client_ip[0]) {
		w2_buf_appendf(&req_buf, "X-Real-IP: %s\r\nX-Forwarded-For: %s\r\nX-Forwarded-Proto: https\r\n",
		               req->client_ip, req->client_ip);
	}
	if (req->body && req->body_len > 0) {
		w2_buf_appendf(&req_buf, "Content-Length: %zu\r\n", req->body_len);
		const char *ct = w2_req_header(req, "Content-Type");
		if (ct) w2_buf_appendf(&req_buf, "Content-Type: %s\r\n", ct);
	}
	w2_buf_append_str(&req_buf, "\r\n");
	if (req->body && req->body_len > 0) {
		w2_buf_append(&req_buf, req->body, req->body_len);
	}

	size_t sent = 0;
	while (sent < req_buf.len) {
		ssize_t w = ssl ? SSL_write(ssl, req_buf.data + sent, (int)(req_buf.len - sent))
		                : send(fd, req_buf.data + sent, req_buf.len - sent, 0);
		if (w <= 0) break;
		sent += (size_t)w;
	}
	w2_buf_free(&req_buf);

	w2_buf raw;
	w2_buf_init(&raw);
	char chunk[8192];
	while (raw.len < 16U * 1024U * 1024U) {
		ssize_t r = ssl ? SSL_read(ssl, chunk, sizeof(chunk)) : recv(fd, chunk, sizeof(chunk), 0);
		if (r <= 0) break;
		w2_buf_append(&raw, chunk, (size_t)r);
	}
	if (ssl) {
		SSL_shutdown(ssl);
		SSL_free(ssl);
		SSL_CTX_free(sctx);
	}
	close(fd);

	const char *hdr_end = raw.data ? strstr(raw.data, "\r\n\r\n") : NULL;
	if (!hdr_end) {
		w2_buf_free(&raw);
		return w2_resp_error(resp, 502, "Invalid upstream HTTP response"), 1;
	}
	int status = 200;
	const char *sp = strchr(raw.data, ' ');
	if (sp && sp < hdr_end) status = atoi(sp + 1);
	if (status < 100 || status > 599) status = 502;

	const char *ctype = "application/octet-stream";
	char ctype_buf[128] = "";
	const char *line = strstr(raw.data, "\r\n");
	while (line && line < hdr_end) {
		line += 2;
		const char *next = strstr(line, "\r\n");
		if (!next || next > hdr_end) break;
		size_t llen = (size_t)(next - line);
		if (llen > 0 && llen < HW_APP_MAX_HDR_LINE) {
			if (strncasecmp(line, "Content-Type:", 13) == 0) {
				const char *v = line + 13;
				while (*v == ' ') v++;
				size_t vl = (size_t)(next - v);
				if (vl >= sizeof(ctype_buf)) vl = sizeof(ctype_buf) - 1;
				memcpy(ctype_buf, v, vl);
				ctype_buf[vl] = '\0';
				ctype = ctype_buf;
			} else if (strncasecmp(line, "Connection:", 11) != 0 &&
			           strncasecmp(line, "Transfer-Encoding:", 18) != 0 &&
			           strncasecmp(line, "Content-Length:", 15) != 0 &&
			           strncasecmp(line, "Access-Control-Allow-Origin:", 28) != 0 &&
			           strncasecmp(line, "Cross-Origin-Opener-Policy:", 27) != 0 &&
			           strncasecmp(line, "Cross-Origin-Embedder-Policy:", 29) != 0 &&
			           strncasecmp(line, "Cross-Origin-Resource-Policy:", 29) != 0) {
				char hbuf[HW_APP_MAX_HDR_LINE];
				memcpy(hbuf, line, llen);
				hbuf[llen] = '\0';
				(void)w2_resp_add_header(resp, hbuf);
			}
		}
		line = next;
	}
	w2_resp_apply_iso(resp, req->path);
	if (!ctx->cfg.host_cors) {
		(void)w2_resp_add_header(resp, "Access-Control-Allow-Origin: *");
	}

	const char *body = hdr_end + 4;
	size_t blen = raw.len - (size_t)(body - raw.data);
	int rc = w2_resp_set_bytes(resp, status, ctype, body, blen);
	w2_buf_free(&raw);
	return rc == 0 ? 1 : -1;
}

/* ---- /cdn/index.js & SW & huRouter paths ----------------------------------------------------- */

static void set_seed_cookie_if_minted(const hw_app_http_req *req, hw_app_http_resp *resp,
                                      const char *seed, bool minted) {
	if (!minted || !seed || !*seed) return;
	char hdr[512];
	snprintf(hdr, sizeof(hdr),
	         "Set-Cookie: re=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=34560000%s",
	         seed, w2_is_https_req(req) ? "; Secure" : "");
	(void)w2_resp_add_header(resp, hdr);
}

static int serve_disk_blob(const char *path, const char *ctype, const char *cache_ctrl, hw_app_http_resp *resp) {
	struct stat st;
	if (!path || !*path || stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
	    (size_t)st.st_size > W2_MAX_STATIC_BYTES) {
		return -1;
	}
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	size_t sz = (size_t)st.st_size;
	uint8_t *buf = sz > 0 ? malloc(sz) : NULL;
	if (sz > 0 && !buf) {
		close(fd);
		return -1;
	}
	size_t got = 0;
	while (got < sz) {
		ssize_t r = read(fd, buf + got, sz - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	close(fd);
	if (cache_ctrl) {
		char hdr[256];
		snprintf(hdr, sizeof(hdr), "Cache-Control: %s", cache_ctrl);
		(void)w2_resp_add_header(resp, hdr);
	}
	int rc = w2_resp_set_bytes(resp, 200, ctype, buf ? (const void *)buf : "", got);
	free(buf);
	return rc;
}

static int serve_fg_subpath(const w2_ctx *ctx, const hw_app_http_req *req, const char *sub,
                            hw_app_http_resp *resp) {
	if (ctx->cfg.fg_dir[0]) {
		char fg_rel[W2_MAX_PATH];
		snprintf(fg_rel, sizeof(fg_rel), "/%s", sub ? sub : "");
		if (w2_serve_static_file(ctx->cfg.fg_dir, fg_rel, req, resp, true,
		                         "public, max-age=3600", true) == 1) {
			if (!ctx->cfg.host_cors) {
				(void)w2_resp_add_header(resp, "Access-Control-Allow-Origin: *");
			}
			return 1;
		}
	}
	if ((ctx->cfg.upstream_fetch_enabled || ctx->cfg.fg_upstream_explicit) && ctx->cfg.fg_upstream[0]) {
		return proxy_fg_upstream(ctx, req, sub ? sub : "", resp);
	}
	return w2_resp_error(resp, 502, "FG upstream unavailable"), 1;
}

int w2_route_cdn(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                 const w2_route_map *routes, bool minted_seed, hw_app_http_resp *resp) {
	const char *m = req->method ? req->method : "GET";
	bool is_get_head = (strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0);

	/* /_astro/<serviceWorker> */
	if (strcmp(path, routes->service_worker) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		(void)w2_resp_add_header(resp, "Service-Worker-Allowed: /");
		char sw_path[W2_MAX_PATH];
		pthread_rwlock_rdlock(&ctx->lock);
		snprintf(sw_path, sizeof(sw_path), "%s", ctx->build.service_worker);
		pthread_rwlock_unlock(&ctx->lock);
		if (sw_path[0] && serve_disk_blob(sw_path, "application/javascript; charset=utf-8",
		                                  "private, no-cache", resp) == 0) {
			return 1;
		}
		return w2_resp_set_bytes(resp, 200, "application/javascript; charset=utf-8",
		                         "// holywisp website2 sw fallback\n", 33), 1;
	}

	/* /cdn/index.js */
	if (strcmp(path, "/cdn/index.js") == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		set_seed_cookie_if_minted(req, resp, routes->seed, minted_seed);
		w2_resp_apply_iso(resp, path);
		char bs_path[W2_MAX_PATH];
		pthread_rwlock_rdlock(&ctx->lock);
		snprintf(bs_path, sizeof(bs_path), "%s", ctx->build.bootstrap);
		pthread_rwlock_unlock(&ctx->lock);
		if (bs_path[0] && serve_disk_blob(bs_path, "application/javascript; charset=utf-8",
		                                  "private, no-store", resp) == 0) {
			return 1;
		}
		w2_buf fallback;
		w2_buf_init(&fallback);
		w2_buf_append_str(&fallback, "window.__HU_ROUTES__=");
		w2_buf rjson;
		w2_buf_init(&rjson);
		w2_serialize_proxy_routes(routes, &rjson);
		w2_buf_append_str(&fallback, rjson.data ? rjson.data : "{}");
		w2_buf_append_str(&fallback, ";");
		w2_buf_free(&rjson);
		(void)w2_resp_add_header(resp, "Cache-Control: private, no-store");
		return w2_resp_set_buf(resp, 200, "application/javascript; charset=utf-8", &fallback), 1;
	}

	/* huRouter webretro path */
	size_t wr_len = strlen(routes->webretro_path);
	if (strcmp(path, routes->webretro_path) == 0 ||
	    (strncmp(path, routes->webretro_path, wr_len) == 0 && path[wr_len] == '/')) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		char rel[W2_MAX_PATH];
		const char *sub = path + wr_len;
		snprintf(rel, sizeof(rel), "/html5/webretro%s", *sub ? sub : "/");
		if (w2_serve_static_file(ctx->cfg.theatre_dir, rel, req, resp, true,
		                         "public, max-age=3600", true) == 1) {
			return 1;
		}
		return w2_resp_error(resp, 404, "Not found"), 1;
	}

	/* huRouter opaque asset prefix */
	if (strncmp(path, routes->asset_prefix, strlen(routes->asset_prefix)) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		char decoded_val[W2_MAX_PATH];
		if (!w2_read_hu_asset_value(routes, path, decoded_val, sizeof(decoded_val)) ||
		    strncmp(decoded_val, "./", 2) != 0) {
			return w2_resp_error(resp, 404, "Not found"), 1;
		}
		if (strcmp(decoded_val, "./html5/fg") == 0) {
			return serve_fg_subpath(ctx, req, "", resp);
		}
		if (strncmp(decoded_val, "./html5/fg/", 11) == 0) {
			return serve_fg_subpath(ctx, req, decoded_val + 11, resp);
		}
		char rel[W2_MAX_PATH];
		snprintf(rel, sizeof(rel), "/%s", decoded_val + 2);
		if (w2_serve_static_file(ctx->cfg.theatre_dir, rel, req, resp, true,
		                         "public, max-age=3600", true) == 1) {
			return 1;
		}
		return w2_resp_error(resp, 404, "Not found"), 1;
	}

	/* huRouter opaque thumbnail image prefix */
	if (strncmp(path, routes->image_prefix, strlen(routes->image_prefix)) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		char img_id[128];
		if (!w2_read_hu_image_id(routes, path, img_id, sizeof(img_id))) {
			return w2_resp_error(resp, 404, "Not found"), 1;
		}
		char rel[256];
		snprintf(rel, sizeof(rel), "/thumbnails/%s.webp", img_id);
		if (w2_serve_static_file(ctx->cfg.theatre_dir, rel, req, resp, false,
		                         "public, max-age=86400", true) == 1) {
			return 1;
		}
		return w2_resp_error(resp, 404, "Not found"), 1;
	}

	// Proxied game route: /cdn/html5/fg and /cdn/html5/fg/*
	if (strcmp(path, "/cdn/html5/fg") == 0) {
		return w2_resp_redirect(resp, 301, "/cdn/html5/fg/"), 1;
	}
	if (strncmp(path, "/cdn/html5/fg/", 14) == 0) {
		return serve_fg_subpath(ctx, req, path + 14, resp);
	}

	// Theatre static CDN (/cdn/* and /theatre/*)
	if (strncmp(path, "/cdn/", 5) == 0 || strncmp(path, "/theatre/", 9) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		const char *rel = (strncmp(path, "/cdn/", 5) == 0) ? (path + 4) : (path + 8);
		if (w2_serve_static_file(ctx->cfg.theatre_dir, rel, req, resp, true,
		                         "public, max-age=3600", true) == 1) {
			return 1;
		}
		return w2_resp_error(resp, 404, "Not found"), 1;
	}

	/* Static assets from dist/client/ (_astro, ruffle, assets) */
	if (strncmp(path, "/_astro/", 8) == 0 || strncmp(path, "/ruffle/", 8) == 0 ||
	    strncmp(path, "/assets/", 8) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		const char *cc = strncmp(path, "/assets/", 8) == 0 ? "public, max-age=3600"
		                                                   : "public, max-age=31536000, immutable";
		if (strncmp(path, "/_astro/", 8) == 0) {
			pthread_rwlock_rdlock(&ctx->lock);
			const char *pub = w2_lookup_build_file(&ctx->build, path);
			if (pub && (strcmp(pub, "/uv/uv.sw.js") == 0 ||
			            strncmp(pub, "/scramjet/controller.", 19) == 0)) {
				cc = "private, no-cache";
			}
			pthread_rwlock_unlock(&ctx->lock);
		}
		if (w2_serve_static_file(ctx->cfg.dist_dir, path, req, resp, true, cc, true) == 1) {
			return 1;
		}
		if (strncmp(path, "/assets/", 8) == 0 && ctx->cfg.public_dir[0]) {
			if (w2_serve_static_file(ctx->cfg.public_dir, path, req, resp, true, cc, true) == 1) {
				return 1;
			}
		}
		/* Fall through to holyWisp site handler when dist_dir is unset or handled by site. */
		return 0;
	}

	return 0;
}

/* ---- WebSocket handler (/cdn/html5/fg/socket) ------------------------------------------------ */

static w2_ws_slot *find_ws_slot_locked(w2_ctx *ctx, uint64_t conn_id) {
	for (size_t i = 0; i < W2_MAX_WS_SLOTS; i++) {
		if (ctx->ws_slots[i].active && ctx->ws_slots[i].conn_id == conn_id) {
			return &ctx->ws_slots[i];
		}
	}
	return NULL;
}

int w2_ws_handle(w2_ctx *ctx, hw_app_ws_conn *conn, const hw_app_ws_frame *frame) {
	if (!ctx || !conn || !conn->path || !frame) return 0;
	if (strcmp(conn->path, "/cdn/html5/fg/socket") != 0 &&
	    strncmp(conn->path, "/cdn/html5/fg/", 14) != 0) {
		return 0;
	}

	if (frame->opcode == HW_APP_WS_OPEN) {
		atomic_fetch_add(&ctx->ws_connections, 1);
		pthread_mutex_lock(&ctx->ws_mu);
		w2_ws_slot *slot = find_ws_slot_locked(ctx, conn->conn_id);
		if (!slot) {
			for (size_t i = 0; i < W2_MAX_WS_SLOTS; i++) {
				if (!ctx->ws_slots[i].active) {
					slot = &ctx->ws_slots[i];
					break;
				}
			}
		}
		if (slot) {
			slot->active = true;
			slot->conn_id = conn->conn_id;
			slot->upstream_fd = -1;
			snprintf(slot->path, sizeof(slot->path), "%s", conn->path);
			conn->app_ud = slot;
		}
		pthread_mutex_unlock(&ctx->ws_mu);
		return 1;
	}

	if (frame->opcode == HW_APP_WS_CLOSE) {
		pthread_mutex_lock(&ctx->ws_mu);
		w2_ws_slot *slot = find_ws_slot_locked(ctx, conn->conn_id);
		if (slot) {
			if (slot->upstream_fd >= 0) close(slot->upstream_fd);
			memset(slot, 0, sizeof(*slot));
			slot->upstream_fd = -1;
		}
		pthread_mutex_unlock(&ctx->ws_mu);
		conn->app_ud = NULL;
		return 1;
	}

	if (frame->opcode == HW_APP_WS_PING) {
		if (conn->send) {
			(void)conn->send(conn, HW_APP_WS_PONG, frame->data, frame->len);
		}
		return 1;
	}

	if (frame->opcode == HW_APP_WS_TEXT || frame->opcode == HW_APP_WS_BINARY) {
		if (conn->send && frame->data && frame->len > 0) {
			(void)conn->send(conn, frame->opcode, frame->data, frame->len);
		}
		return 1;
	}

	return 1;
}
