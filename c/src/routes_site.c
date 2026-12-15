// routes_site.c - Astro HTML template SSR injector, site utility APIs (/api/status, /api/config,
//                 /api/search, /api/cloakicon, /api/bare/, /ads.txt, /manifest.json, /robots.txt),
//                 /pro/*, /admin/*, /register, /uv, /sj, /flash, /hub/*, /settings/*.
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openssl/ssl.h>

/* ---- Search engines & categories (matching src/lib/searchEngines.ts & gameCategories.ts) ----- */

typedef struct w2_search_engine_def {
	const char *name;
	const char *format;
} w2_search_engine_def;

static const w2_search_engine_def K_SEARCH_ENGINES[] = {
    {"Google", "https://www.google.com/search?q=%s"},
    {"DuckDuckGo", "https://html.duckduckgo.com/html/?q=%s"},
    {"Bing", "https://www.bing.com/search?q=%s"},
    {"Wikipedia", "https://en.wikipedia.org/wiki/Special:Search?search=%s"},
    {"Reddit", "https://www.reddit.com/search/?q=%s"},
    {"Hacker News", "https://hn.algolia.com/?query=%s"},
};

typedef struct w2_hub_cat_def {
	const char *id;
	const char *name;
} w2_hub_cat_def;

static const w2_hub_cat_def K_HUB_CATEGORIES[] = {
    {"action", "Action"},     {"platformer", "Platformer"}, {"shooter", "Shooter"}, {"rpg", "RPG"},
    {"sandbox", "Sandbox"},   {"survival", "Survival"},     {"sports", "Sports"},   {"puzzle", "Puzzle"},
};

static const w2_hub_cat_def *find_hub_category(const char *id) {
	if (!id || !*id) return NULL;
	for (size_t i = 0; i < sizeof(K_HUB_CATEGORIES) / sizeof(K_HUB_CATEGORIES[0]); i++) {
		if (strcmp(K_HUB_CATEGORIES[i].id, id) == 0) return &K_HUB_CATEGORIES[i];
	}
	return NULL;
}

/* ---- Cookie / siteConfig helpers ------------------------------------------------------------- */

static void decode_transport_cookie(const hw_app_http_req *req, char *out, size_t cap) {
	char v[32] = "";
	if (w2_cookie_get(req, "trans", v, sizeof(v))) {
		if (strcmp(v, "b") == 0 || strcmp(v, "bare") == 0) {
			snprintf(out, cap, "bare");
			return;
		}
		if (strcmp(v, "e") == 0 || strcmp(v, "epoxy") == 0) {
			snprintf(out, cap, "epoxy");
			return;
		}
	}
	snprintf(out, cap, "epoxy");
}

static void decode_engine_cookie(const hw_app_http_req *req, char *out, size_t cap) {
	char v[32] = "";
	if (w2_cookie_get(req, "engine", v, sizeof(v))) {
		if (strcmp(v, "2") == 0 || strcmp(v, "sj") == 0) {
			snprintf(out, cap, "sj");
			return;
		}
		if (strcmp(v, "1") == 0 || strcmp(v, "uv") == 0) {
			snprintf(out, cap, "uv");
			return;
		}
	}
	snprintf(out, cap, "uv");
}

static int decode_search_engine_cookie(const hw_app_http_req *req) {
	char v[16] = "";
	if (w2_cookie_get(req, "srch", v, sizeof(v)) && v[0] >= '0' && v[0] <= '9' && v[1] == '\0') {
		int idx = v[0] - '0';
		if (idx >= 0 && idx < (int)(sizeof(K_SEARCH_ENGINES) / sizeof(K_SEARCH_ENGINES[0]))) return idx;
	}
	return 1; /* DuckDuckGo */
}

static void decode_proxy_mode_cookie(const hw_app_http_req *req, char *out, size_t cap) {
	char v[32] = "";
	if (w2_cookie_get(req, "prx", v, sizeof(v))) {
		if (strcmp(v, "embedded") == 0 || strcmp(v, "redirect") == 0 || strcmp(v, "about:blank") == 0) {
			snprintf(out, cap, "%s", v);
			return;
		}
	}
	snprintf(out, cap, "embedded");
}

static void decode_relay_cookie(const hw_app_http_req *req, const char *name, const char *legacy,
                                const char *def_val, char *out, size_t cap) {
	char raw[512] = "";
	if (w2_cookie_get(req, name, raw, sizeof(raw)) && raw[0]) {
		uint8_t dec[512];
		size_t dlen = 0;
		if (w2_base64url_decode(raw, strlen(raw), dec, sizeof(dec) - 1, &dlen) == 0 && dlen > 0) {
			dec[dlen] = '\0';
			snprintf(out, cap, "%s", (const char *)dec);
			return;
		}
	}
	if (legacy && w2_cookie_get(req, legacy, raw, sizeof(raw)) && raw[0]) {
		snprintf(out, cap, "%s", raw);
		return;
	}
	snprintf(out, cap, "%s", def_val);
}

static void build_site_config_json(const w2_ctx *ctx, const hw_app_http_req *req,
                                   const w2_route_map *routes, w2_buf *out) {
	char transport[16], engine[16], bare[512], wisp[512];
	decode_transport_cookie(req, transport, sizeof(transport));
	decode_engine_cookie(req, engine, sizeof(engine));
	decode_relay_cookie(req, "ra", "bareServer", ctx->cfg.bare_url, bare, sizeof(bare));
	decode_relay_cookie(req, "rb", "wispServer", ctx->cfg.wisp_url, wisp, sizeof(wisp));

	char adblock_v[16] = "", noscript_v[16] = "", tor_v[16] = "";
	bool adblock = !(w2_cookie_get(req, "adblock", adblock_v, sizeof(adblock_v)) && strcmp(adblock_v, "0") == 0);
	bool noscript = (w2_cookie_get(req, "noscript", noscript_v, sizeof(noscript_v)) && strcmp(noscript_v, "1") == 0);
	bool tor = ctx->cfg.tor_available &&
	           (w2_cookie_get(req, "t", tor_v, sizeof(tor_v)) && strcmp(tor_v, "1") == 0);

	w2_buf routes_json;
	w2_buf_init(&routes_json);
	w2_serialize_proxy_routes(routes, &routes_json);

	w2_buf_append_str(out, "{\"transport\":");
	w2_buf_append_json_str(out, transport);
	w2_buf_append_str(out, ",\"engine\":");
	w2_buf_append_json_str(out, engine);
	w2_buf_append_str(out, ",\"adblock\":");
	w2_buf_append_json_str(out, adblock ? "1" : "0");
	w2_buf_append_str(out, ",\"noscript\":");
	w2_buf_append_json_str(out, noscript ? "1" : "0");
	w2_buf_append_str(out, ",\"bare\":");
	w2_buf_append_json_str(out, bare);
	w2_buf_append_str(out, ",\"wisp\":");
	w2_buf_append_json_str(out, wisp);
	w2_buf_append_str(out, ",\"defaultBare\":");
	w2_buf_append_json_str(out, ctx->cfg.bare_url);
	w2_buf_append_str(out, ",\"defaultWisp\":");
	w2_buf_append_json_str(out, ctx->cfg.wisp_url);
	w2_buf_append_str(out, ",\"torAvailable\":");
	w2_buf_append_json_str(out, ctx->cfg.tor_available ? "1" : "0");
	w2_buf_append_str(out, ",\"tor\":");
	w2_buf_append_json_str(out, tor ? "1" : "0");
	w2_buf_append_str(out, ",\"routes\":");
	w2_buf_append_json_str(out, routes_json.data ? routes_json.data : "{}");
	w2_buf_append_char(out, '}');
	w2_buf_free(&routes_json);
}

/* ---- Buffer substring replacement helpers ---------------------------------------------------- */

static void buf_replace_span(w2_buf *b, size_t start, size_t end, const char *repl, size_t rlen) {
	if (!b || b->oom || !b->data || start > end || end > b->len) return;
	size_t old_len = end - start;
	if (rlen > old_len) {
		size_t orig_len = b->len;
		w2_buf tmp;
		w2_buf_init(&tmp);
		w2_buf_append(&tmp, b->data, start);
		w2_buf_append(&tmp, repl, rlen);
		w2_buf_append(&tmp, b->data + end, orig_len - end);
		if (tmp.oom) {
			w2_buf_free(&tmp);
			b->oom = true;
			return;
		}
		free(b->data);
		*b = tmp;
		return;
	}
	if (rlen > 0) memcpy(b->data + start, repl, rlen);
	if (rlen < old_len) {
		memmove(b->data + start + rlen, b->data + end, b->len - end + 1);
		b->len -= (old_len - rlen);
	}
}

static bool buf_replace_first_from(w2_buf *b, size_t from, const char *needle, const char *repl) {
	if (!b || !b->data || !needle || !*needle || from > b->len) return false;
	const char *hit = strstr(b->data + from, needle);
	if (!hit) return false;
	size_t start = (size_t)(hit - b->data);
	size_t nlen = strlen(needle);
	size_t rlen = repl ? strlen(repl) : 0;
	buf_replace_span(b, start, start + nlen, repl ? repl : "", rlen);
	return true;
}

static bool buf_replace_first(w2_buf *b, const char *needle, const char *repl) {
	return buf_replace_first_from(b, 0, needle, repl);
}

static void buf_replace_all(w2_buf *b, const char *needle, const char *repl) {
	if (!b || !b->data || !needle || !*needle) return;
	size_t pos = 0;
	size_t nlen = strlen(needle);
	size_t rlen = repl ? strlen(repl) : 0;
	while (pos <= b->len) {
		const char *hit = strstr(b->data + pos, needle);
		if (!hit) break;
		size_t start = (size_t)(hit - b->data);
		buf_replace_span(b, start, start + nlen, repl ? repl : "", rlen);
		if (b->oom) break;
		pos = start + rlen;
	}
}

static bool buf_replace_tag_inner(w2_buf *b, const char *open_prefix, const char *close_tag, const char *new_inner) {
	if (!b || !b->data || !open_prefix || !close_tag) return false;
	const char *p = strstr(b->data, open_prefix);
	if (!p) return false;
	const char *gt = strchr(p + strlen(open_prefix) - 1, '>');
	if (!gt) return false;
	const char *inner_start = gt + 1;
	const char *inner_end = strstr(inner_start, close_tag);
	if (!inner_end) return false;
	buf_replace_span(b, (size_t)(inner_start - b->data), (size_t)(inner_end - b->data),
	                 new_inner ? new_inner : "", new_inner ? strlen(new_inner) : 0);
	return true;
}

static void buf_strip_tag(w2_buf *b, const char *open_prefix, const char *close_tag) {
	if (!b || !b->data || !open_prefix || !close_tag) return;
	for (;;) {
		const char *p = strstr(b->data, open_prefix);
		if (!p) break;
		const char *end = strstr(p + strlen(open_prefix), close_tag);
		if (!end) break;
		end += strlen(close_tag);
		buf_replace_span(b, (size_t)(p - b->data), (size_t)(end - b->data), "", 0);
		if (b->oom) break;
	}
}

static void apply_common_headers_and_crypto(const w2_ctx *ctx, const hw_app_http_req *req,
                                            const w2_route_map *routes, bool minted_seed,
                                            hw_app_http_resp *resp, bool force_noindex,
                                            bool *is_main_out, char theme_out[16],
                                            char eckey_out[128], w2_buf *enc_cipher_out) {
	if (minted_seed && routes->seed[0]) {
		char hdr[512];
		snprintf(hdr, sizeof(hdr),
		         "Set-Cookie: re=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=34560000%s",
		         routes->seed, w2_is_https_req(req) ? "; Secure" : "");
		(void)w2_resp_add_header(resp, hdr);
	}
	bool is_main = w2_is_main_website(ctx, req);
	if (is_main_out) *is_main_out = is_main;
	if (!is_main || force_noindex) {
		(void)w2_resp_add_header(resp, "X-Robots-Tag: noindex");
	}
	w2_resp_apply_iso(resp, req ? req->path : "/");

	snprintf(theme_out, 16, "day");
	char tc[16] = "";
	if (w2_cookie_get(req, "theme", tc, sizeof(tc)) && (strcmp(tc, "day") == 0 || strcmp(tc, "night") == 0)) {
		snprintf(theme_out, 16, "%s", tc);
	}

	w2_buf sc_json;
	w2_buf_init(&sc_json);
	build_site_config_json(ctx, req, routes, &sc_json);

	size_t cipher_cap = ((sc_json.len + 32) / 3) * 4 + 16;
	char *cipher = malloc(cipher_cap);
	if (!cipher || w2_cloak_encrypt(sc_json.data ? sc_json.data : "{}", sc_json.len,
	                                eckey_out, 128, cipher, cipher_cap) != 0) {
		free(cipher);
		w2_buf_free(&sc_json);
		eckey_out[0] = '\0';
		return;
	}
	w2_buf_free(&sc_json);
	w2_url_encode(cipher, enc_cipher_out);
	free(cipher);
}

static void inject_common_into_template(w2_buf *html, const w2_ctx *ctx, const hw_app_http_req *req,
                                        const w2_route_map *routes, bool is_main, bool force_noindex,
                                        const char *theme, const char *eckey, const char *enc_cipher) {
	if (strcmp(theme, "night") == 0) {
		(void)buf_replace_first(html, "data-theme=\"day\"", "data-theme=\"night\"");
		(void)buf_replace_first(html, "<meta name=\"theme-color\" content=\"#d8dee9\">",
		                        "<meta name=\"theme-color\" content=\"#2e3440\">");
	}

	if (!is_main && !force_noindex && html->data) {
		(void)buf_replace_first(html, "<link rel=\"manifest\" href=\"/manifest.json\">", "");
		(void)buf_replace_first(html, "<meta name=\"twitter:card\" content=\"summary_large_image\">", "");
		(void)buf_replace_first(html, "<meta name=\"og:image\" content=\"/tnbanner.jpg\">", "");
		(void)buf_replace_first(html, "<link rel=\"sitemap\" href=\"/sitemap-index.xml\">", "");
		buf_strip_tag(html, "<meta name=\"description\" content=\"", ">");
		buf_strip_tag(html, "<script type=\"application/ld+json\">", "</script>");
		if (!strstr(html->data, "<meta name=\"robots\"")) {
			(void)buf_replace_first(html, "</head>", "<meta name=\"robots\" content=\"noindex\"></head>");
		}
	} else if (force_noindex && html->data && !strstr(html->data, "<meta name=\"robots\"")) {
		(void)buf_replace_first(html, "</head>", "<meta name=\"robots\" content=\"noindex\"></head>");
	}

	/* Apply user's tab cloak cookie if set and page uses MainLayout shortcut icon. */
	char cloak_raw[1024] = "";
	if (w2_cookie_get(req, "cloak", cloak_raw, sizeof(cloak_raw)) && cloak_raw[0]) {
		char ctitle[256] = "", cicon[512] = "";
		if (w2_query_get(cloak_raw, "title", ctitle, sizeof(ctitle)) && ctitle[0]) {
			w2_buf esc_title;
			w2_buf_init(&esc_title);
			w2_buf_append_html_esc(&esc_title, ctitle);
			(void)buf_replace_tag_inner(html, "<title>", "</title>",
			                            esc_title.data ? esc_title.data : "");
			w2_buf_free(&esc_title);

			if (w2_query_get(cloak_raw, "icon", cicon, sizeof(cicon))) {
				w2_buf icon_tag;
				w2_buf_init(&icon_tag);
				if (cicon[0] == '\0') {
					w2_buf_append_str(&icon_tag, "<link rel=\"shortcut icon\" href=\"data:,\">");
				} else {
					w2_buf enc_ic;
					w2_buf_init(&enc_ic);
					w2_url_encode(cicon, &enc_ic);
					w2_buf_append_str(&icon_tag, "<link rel=\"shortcut icon\" href=\"/api/cloakicon?");
					w2_buf_append_html_esc(&icon_tag, enc_ic.data ? enc_ic.data : "");
					w2_buf_append_str(&icon_tag, "\">");
					w2_buf_free(&enc_ic);
				}
				(void)buf_replace_first(html, "<link rel=\"shortcut icon\" href=\"/h.ico\">",
				                        icon_tag.data ? icon_tag.data : "");
				w2_buf_free(&icon_tag);
			}
		}
	}
	(void)ctx;

	/* Replace #eckey inner text. */
	(void)buf_replace_tag_inner(html, "<div id=\"eckey\" style=\"display:none\">", "</div>", eckey);

	/* Replace the 5 proxy vendor <script src="..."> tags immediately preceding ._siteConfig_ */
	if (html->data) {
		const char *sc_div = strstr(html->data, "<div class=\"_siteConfig_");
		if (sc_div) {
			size_t sc_off = (size_t)(sc_div - html->data);
			size_t run_start = sc_off;
			/* Walk backwards across up to 5 contiguous <script src="...">...</script> tags. */
			for (int k = 0; k < 5 && run_start >= 9; k++) {
				if (memcmp(html->data + run_start - 9, "</script>", 9) != 0) break;
				size_t p = run_start - 9;
				bool found_open = false;
				while (p > 0) {
					p--;
					if (html->data[p] == '<' &&
					    strncmp(html->data + p, "<script src=\"", 13) == 0) {
						run_start = p;
						found_open = true;
						break;
					}
					if (html->data[p] == '<') break;
				}
				if (!found_open) break;
			}
			w2_buf scripts;
			w2_buf_init(&scripts);
			w2_buf_append_str(&scripts, "<script src=\"");
			w2_buf_append_html_esc(&scripts, routes->baremux_index);
			w2_buf_append_str(&scripts, "\" defer></script><script src=\"");
			w2_buf_append_html_esc(&scripts, routes->uv_bundle);
			w2_buf_append_str(&scripts, "\"></script><script src=\"");
			w2_buf_append_html_esc(&scripts, routes->uv_config);
			w2_buf_append_str(&scripts, "\"></script><script src=\"");
			w2_buf_append_html_esc(&scripts, routes->sj_js);
			w2_buf_append_str(&scripts, "\"></script><script src=\"");
			w2_buf_append_html_esc(&scripts, routes->sj_ctrl_api);
			w2_buf_append_str(&scripts, "\"></script>");
			if (run_start < sc_off && scripts.data) {
				buf_replace_span(html, run_start, sc_off, scripts.data, scripts.len);
			}
			w2_buf_free(&scripts);
		}
	}

	/* Replace ._siteConfig_ inner ciphertext. */
	(void)buf_replace_tag_inner(html, "<div class=\"_siteConfig_", "</div>", enc_cipher);
}

static void inject_omnibox_settings(w2_buf *html, const hw_app_http_req *req) {
	int srch = decode_search_engine_cookie(req);
	if (srch != 1) {
		char fmt_attr[256], ph_attr[128];
		snprintf(fmt_attr, sizeof(fmt_attr), "data-search-format=\"%s\"", K_SEARCH_ENGINES[srch].format);
		snprintf(ph_attr, sizeof(ph_attr), "placeholder=\"Search %s or type a URL\"", K_SEARCH_ENGINES[srch].name);
		(void)buf_replace_first(html, "data-search-format=\"https://html.duckduckgo.com/html/?q=%s\"", fmt_attr);
		(void)buf_replace_first(html, "placeholder=\"Search DuckDuckGo or type a URL\"", ph_attr);
	}
	char prx[32];
	decode_proxy_mode_cookie(req, prx, sizeof(prx));
	if (strcmp(prx, "embedded") != 0) {
		char pm_attr[64];
		snprintf(pm_attr, sizeof(pm_attr), "data-proxy-mode=\"%s\"", prx);
		(void)buf_replace_first(html, "data-proxy-mode=\"embedded\"", pm_attr);
	}
}

static void update_theme_select(w2_buf *html, const char *select_id, int selected_idx, const char *selected_label) {
	if (!html || !html->data || !select_id || !selected_label) return;
	char needle[96];
	snprintf(needle, sizeof(needle), "id=\"%s\"", select_id);
	const char *id_pos = strstr(html->data, needle);
	if (!id_pos) return;

	/* Find opening <div data-ts= before id_pos. */
	const char *open_div = id_pos;
	while (open_div > html->data) {
		if (strncmp(open_div, "<div data-ts=", 13) == 0) break;
		open_div--;
	}
	if (strncmp(open_div, "<div data-ts=", 13) != 0) return;

	size_t open_off = (size_t)(open_div - html->data);
	const char *tag_gt = strchr(id_pos, '>');
	if (!tag_gt) return;
	size_t gt_off = (size_t)(tag_gt - html->data);

	/* Replace or insert data-selected="..." inside opening tag. */
	const char *ds = strstr(html->data + open_off, "data-selected=\"");
	if (ds && ds < html->data + gt_off) {
		const char *ds_end = strchr(ds + 15, '"');
		if (ds_end && ds_end < html->data + gt_off) {
			size_t ds_start_off = (size_t)(ds - html->data);
			size_t ds_end_off = (size_t)(ds_end + 1 - html->data);
			if (selected_idx <= 0) {
				/* Remove leading space + data-selected="..." */
				if (ds_start_off > 0 && html->data[ds_start_off - 1] == ' ') ds_start_off--;
				buf_replace_span(html, ds_start_off, ds_end_off, "", 0);
			} else {
				char rep[48];
				int rn = snprintf(rep, sizeof(rep), "data-selected=\"%d\"", selected_idx);
				buf_replace_span(html, ds_start_off, ds_end_off, rep, (size_t)rn);
			}
		}
	} else if (selected_idx > 0) {
		char ins[48];
		int in = snprintf(ins, sizeof(ins), " data-selected=\"%d\"", selected_idx);
		size_t id_off = (size_t)(strstr(html->data + open_off, needle) - html->data);
		buf_replace_span(html, id_off + strlen(needle), id_off + strlen(needle), ins, (size_t)in);
	}

	/* Update <span data-ts-name><span>...</span></span> after open_off. */
	const char *ts_name = strstr(html->data + open_off, "<span data-ts-name><span>");
	if (ts_name) {
		const char *lbl_start = ts_name + 25;
		const char *lbl_end = strstr(lbl_start, "</span></span>");
		if (lbl_end) {
			w2_buf esc;
			w2_buf_init(&esc);
			w2_buf_append_html_esc(&esc, selected_label);
			buf_replace_span(html, (size_t)(lbl_start - html->data), (size_t)(lbl_end - html->data),
			                 esc.data ? esc.data : "", esc.len);
			w2_buf_free(&esc);
		}
	}
}

static void inject_settings_uv_selects(const w2_ctx *ctx, w2_buf *html, const hw_app_http_req *req) {
	char prx[32], trans[16], eng[16], adv[16] = "", nsv[16] = "", tv[16] = "";
	decode_proxy_mode_cookie(req, prx, sizeof(prx));
	decode_transport_cookie(req, trans, sizeof(trans));
	decode_engine_cookie(req, eng, sizeof(eng));
	int srch = decode_search_engine_cookie(req);
	bool adblock = !(w2_cookie_get(req, "adblock", adv, sizeof(adv)) && strcmp(adv, "0") == 0);
	bool noscript = (w2_cookie_get(req, "noscript", nsv, sizeof(nsv)) && strcmp(nsv, "1") == 0);
	bool tor = ctx->cfg.tor_available && (w2_cookie_get(req, "t", tv, sizeof(tv)) && strcmp(tv, "1") == 0);

	int prx_idx = 0;
	const char *prx_lbl = "Embedded";
	if (strcmp(prx, "redirect") == 0) {
		prx_idx = 1;
		prx_lbl = "Redirect";
	} else if (strcmp(prx, "about:blank") == 0) {
		prx_idx = 2;
		prx_lbl = "about:blank";
	}
	update_theme_select(html, "proxyMode", prx_idx, prx_lbl);
	update_theme_select(html, "searchEngine", srch, K_SEARCH_ENGINES[srch].name);
	update_theme_select(html, "routeVia", strcmp(trans, "bare") == 0 ? 1 : 0,
	                    strcmp(trans, "bare") == 0 ? "Bare" : "Epoxy");
	update_theme_select(html, "proxyEngine", strcmp(eng, "sj") == 0 ? 1 : 0,
	                    strcmp(eng, "sj") == 0 ? "Scramjet" : "Ultraviolet");
	update_theme_select(html, "adblock", adblock ? 1 : 0, adblock ? "On" : "Off");
	update_theme_select(html, "noscript", noscript ? 1 : 0, noscript ? "On" : "Off");
	if (tor) update_theme_select(html, "tor", 1, "On");
}

static void render_html_shell(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                              bool minted_seed, hw_app_http_resp *resp, int status,
                              const char *title, const char *body_html, bool include_nav,
                              bool force_noindex) {
	bool is_main = true;
	char theme[16] = "day", eckey[128] = "";
	w2_buf enc_cipher;
	w2_buf_init(&enc_cipher);
	apply_common_headers_and_crypto(ctx, req, routes, minted_seed, resp, force_noindex, &is_main, theme, eckey,
	                                &enc_cipher);
	if (!eckey[0]) {
		w2_buf_free(&enc_cipher);
		w2_resp_error(resp, 500, "Encryption error");
		return;
	}

	w2_buf html;
	w2_buf_init(&html);
	w2_buf_append_str(&html, "<!DOCTYPE html><html lang=\"en\" data-theme=\"");
	w2_buf_append_html_esc(&html, theme);
	w2_buf_append_str(&html, "\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">");
	w2_buf_append_str(&html, "<title>");
	w2_buf_append_html_esc(&html, title ? title : "Holy Unblocker");
	w2_buf_append_str(&html, "</title><link rel=\"shortcut icon\" href=\"/h.ico\">");
	w2_buf_appendf(&html, "<meta name=\"theme-color\" content=\"%s\">",
	               strcmp(theme, "day") == 0 ? "#d8dee9" : "#2e3440");
	if (is_main && !force_noindex) {
		w2_buf_append_str(&html, "<link rel=\"manifest\" href=\"/manifest.json\">"
		                         "<link rel=\"sitemap\" href=\"/sitemap-index.xml\">");
	} else {
		w2_buf_append_str(&html, "<meta name=\"robots\" content=\"noindex\">");
	}
	pthread_rwlock_rdlock((pthread_rwlock_t *)&ctx->lock);
	for (size_t i = 0; i < ctx->astro_css_count; i++) {
		w2_buf_append_str(&html, "<link rel=\"stylesheet\" href=\"");
		w2_buf_append_html_esc(&html, ctx->astro_css[i]);
		w2_buf_append_str(&html, "\">");
	}
	pthread_rwlock_unlock((pthread_rwlock_t *)&ctx->lock);
	w2_buf_append_str(&html, "</head><body>");
	w2_buf_append_str(&html, "<div id=\"eckey\" style=\"display:none\">");
	w2_buf_append_html_esc(&html, eckey);
	w2_buf_append_str(&html, "</div>");
	if (include_nav) {
		w2_buf_append_str(&html,
		                  "<nav><a href=\"/\">Home</a> <a href=\"/uv\">Ultraviolet</a> "
		                  "<a href=\"/sj\">Scramjet</a> <a href=\"/hub/\">Arcade</a> "
		                  "<a href=\"/settings/\">Settings</a> <a href=\"/faq\">FAQ</a></nav>");
	}
	w2_buf_append_str(&html, body_html ? body_html : "");
	w2_buf_append_str(&html, "<script src=\"");
	w2_buf_append_html_esc(&html, routes->baremux_index);
	w2_buf_append_str(&html, "\" defer></script><script src=\"");
	w2_buf_append_html_esc(&html, routes->uv_bundle);
	w2_buf_append_str(&html, "\"></script><script src=\"");
	w2_buf_append_html_esc(&html, routes->uv_config);
	w2_buf_append_str(&html, "\"></script><script src=\"");
	w2_buf_append_html_esc(&html, routes->sj_js);
	w2_buf_append_str(&html, "\"></script><script src=\"");
	w2_buf_append_html_esc(&html, routes->sj_ctrl_api);
	w2_buf_append_str(&html, "\"></script>");
	w2_buf_append_str(&html, "<div class=\"_siteConfig_ka1xe_1\" style=\"display:none\">");
	w2_buf_append_html_esc(&html, enc_cipher.data ? enc_cipher.data : "");
	w2_buf_append_str(&html, "</div></body></html>");
	w2_buf_free(&enc_cipher);
	(void)w2_resp_set_buf(resp, status, "text/html; charset=utf-8", &html);
}

static int serve_template_buf(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                              bool minted_seed, hw_app_http_resp *resp, int status, w2_buf *html,
                              bool force_noindex) {
	bool is_main = true;
	char theme[16] = "day", eckey[128] = "";
	w2_buf enc_cipher;
	w2_buf_init(&enc_cipher);
	apply_common_headers_and_crypto(ctx, req, routes, minted_seed, resp, force_noindex, &is_main, theme, eckey,
	                                &enc_cipher);
	if (!eckey[0]) {
		w2_buf_free(&enc_cipher);
		w2_buf_free(html);
		w2_resp_error(resp, 500, "Encryption error");
		return 1;
	}
	inject_common_into_template(html, ctx, req, routes, is_main, force_noindex, theme, eckey,
	                            enc_cipher.data ? enc_cipher.data : "");
	w2_buf_free(&enc_cipher);
	(void)w2_resp_set_buf(resp, status, "text/html; charset=utf-8", html);
	return 1;
}

static bool load_template_buf(const w2_ctx *ctx, const char *tpl_name, w2_buf *out) {
	size_t len = 0;
	char *raw = w2_dup_template(ctx, tpl_name, &len);
	if (!raw) return false;
	w2_buf_init(out);
	w2_buf_append(out, raw, len);
	free(raw);
	return !out->oom;
}

/* ---- Hub / Theatre HTML rendering helpers ---------------------------------------------------- */

static void inject_theatre_search_count(const w2_ctx *ctx, w2_buf *html) {
	int64_t total = 0;
	if (w2_theatre_count_public(ctx, &total) == 0 && total > 0) {
		char ph[64];
		snprintf(ph, sizeof(ph), "placeholder=\"Search %lld games\"", (long long)total);
		(void)buf_replace_first(html, "placeholder=\"Search 1 games\"", ph);
	}
}

static void append_theatre_item_html(w2_buf *out, const w2_route_map *routes, const char *id, const char *name) {
	char img_path[768] = "", launch_path[768] = "";
	(void)w2_create_hu_image_path(routes, id ? id : "", img_path, sizeof(img_path));
	(void)w2_create_hu_launch_path(routes, id ? id : "", launch_path, sizeof(launch_path));

	w2_buf_append_str(out, "<a class=\"_item_1iita_16\" href=\"");
	w2_buf_append_html_esc(out, launch_path);
	w2_buf_append_str(out, "\" title=\"");
	w2_buf_append_html_esc(out, name ? name : "");
	w2_buf_append_str(out,
	                  "\" data-item data-load data-astro-prefetch=\"false\">"
	                  "<div class=\"_thumbnail_1iita_117\"><img alt=\"\" loading=\"lazy\" "
	                  "onload=\"this.parentNode.parentNode.removeAttribute('data-load')\" src=\"");
	w2_buf_append_html_esc(out, img_path);
	w2_buf_append_str(out, "\"></div><div class=\"_name_1iita_24\"><span>");
	w2_buf_append_html_esc(out, name ? name : "");
	w2_buf_append_str(out, "</span></div></a>");
}

static void map_sort_param(const char *sort_param, bool allow_recent, const char **norm_sort_out,
                           const char **sort_label_out, const char **api_sort_out,
                           const char **api_order_out) {
	if (sort_param && strcmp(sort_param, "leastPopular") == 0) {
		*norm_sort_out = "leastPopular";
		*sort_label_out = "Least Popular";
		*api_sort_out = "plays";
		*api_order_out = "asc";
	} else if (allow_recent && sort_param && strcmp(sort_param, "recentlyAddedDESC") == 0) {
		*norm_sort_out = "recentlyAddedDESC";
		*sort_label_out = "Recently Added";
		*api_sort_out = "index";
		*api_order_out = "desc";
	} else if (allow_recent && sort_param && strcmp(sort_param, "recentlyAddedASC") == 0) {
		*norm_sort_out = "recentlyAddedASC";
		*sort_label_out = "Oldest First";
		*api_sort_out = "index";
		*api_order_out = "asc";
	} else if (sort_param && strcmp(sort_param, "nameASC") == 0) {
		*norm_sort_out = "nameASC";
		*sort_label_out = "Name (A-Z)";
		*api_sort_out = "name";
		*api_order_out = "asc";
	} else if (sort_param && strcmp(sort_param, "nameDESC") == 0) {
		*norm_sort_out = "nameDESC";
		*sort_label_out = "Name (Z-A)";
		*api_sort_out = "name";
		*api_order_out = "desc";
	} else {
		*norm_sort_out = "mostPopular";
		*sort_label_out = "Most Popular";
		*api_sort_out = "plays";
		*api_order_out = "desc";
	}
}

static int sort_idx_for_value(const char *norm_sort, bool allow_recent) {
	if (strcmp(norm_sort, "leastPopular") == 0) return 1;
	if (allow_recent) {
		if (strcmp(norm_sort, "recentlyAddedDESC") == 0) return 2;
		if (strcmp(norm_sort, "recentlyAddedASC") == 0) return 3;
		if (strcmp(norm_sort, "nameASC") == 0) return 4;
		if (strcmp(norm_sort, "nameDESC") == 0) return 5;
	} else {
		if (strcmp(norm_sort, "nameASC") == 0) return 2;
		if (strcmp(norm_sort, "nameDESC") == 0) return 3;
	}
	return 0;
}

static void render_controls_html(const char *controls_json, w2_buf *out, bool *has_controls_out) {
	*has_controls_out = false;
	if (!controls_json || controls_json[0] != '[') return;

	const char *p = controls_json + 1;
	while (*p) {
		while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if (*p == ']' || !*p) break;
		if (*p != '{') break;
		const char *obj_start = p;
		int depth = 0;
		bool in_str = false;
		while (*p) {
			char c = *p++;
			if (c == '"' && (p - obj_start < 2 || p[-2] != '\\')) in_str = !in_str;
			else if (!in_str) {
				if (c == '{') depth++;
				else if (c == '}') {
					depth--;
					if (depth == 0) break;
				}
			}
		}
		size_t obj_len = (size_t)(p - obj_start);
		char label[128] = "";
		(void)w2_json_get_str((const uint8_t *)obj_start, obj_len, "label", label, sizeof(label));

		char keys_raw[512] = "";
		w2_buf visuals;
		w2_buf_init(&visuals);
		if (w2_json_get_raw((const uint8_t *)obj_start, obj_len, "keys", keys_raw, sizeof(keys_raw)) == 1 &&
		    keys_raw[0] == '[') {
			const char *kp = keys_raw + 1;
			while (*kp) {
				while (*kp == ' ' || *kp == ',' || *kp == '\t' || *kp == '\r' || *kp == '\n') kp++;
				if (*kp == ']' || !*kp) break;
				if (*kp != '"') break;
				kp++;
				const char *ks = kp;
				while (*kp && *kp != '"') {
					if (*kp == '\\' && kp[1]) kp++;
					kp++;
				}
				char key[64];
				size_t klen = (size_t)(kp - ks);
				if (klen >= sizeof(key)) klen = sizeof(key) - 1;
				memcpy(key, ks, klen);
				key[klen] = '\0';
				if (*kp == '"') kp++;

				if (strcmp(key, "arrows") == 0) {
					w2_buf_append_str(
					    &visuals,
					    "<div class=\"_move_1970w_220\">"
					    "<div class=\"_controlKey_1970w_226\"><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\"><path d=\"m7 14 5-5 5 5z\"/></svg></div>"
					    "<div class=\"_controlKey_1970w_226\"><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\"><path d=\"m14 7-5 5 5 5z\"/></svg></div>"
					    "<div class=\"_controlKey_1970w_226\"><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\"><path d=\"m7 10 5 5 5-5z\"/></svg></div>"
					    "<div class=\"_controlKey_1970w_226\"><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\"><path d=\"m10 17 5-5-5-5z\"/></svg></div>"
					    "</div>");
				} else if (strcmp(key, "wasd") == 0) {
					w2_buf_append_str(
					    &visuals,
					    "<div class=\"_move_1970w_220\">"
					    "<div class=\"_controlKey_1970w_226\">W</div>"
					    "<div class=\"_controlKey_1970w_226\">A</div>"
					    "<div class=\"_controlKey_1970w_226\">S</div>"
					    "<div class=\"_controlKey_1970w_226\">D</div>"
					    "</div>");
				} else if (key[0]) {
					w2_buf_append_str(&visuals, "<div class=\"_controlKey_1970w_226");
					if (strcmp(key, "Space") == 0) w2_buf_append_str(&visuals, " _keySpace_1970w_241");
					else if (strcmp(key, "Enter") == 0) w2_buf_append_str(&visuals, " _keyEnter_1970w_244");
					w2_buf_append_str(&visuals, "\">");
					w2_buf_append_html_esc(&visuals, key);
					w2_buf_append_str(&visuals, "</div>");
				}
			}
		}

		w2_buf_append_str(out, "<div class=\"_control_1970w_41\"><div class=\"_visuals_1970w_213\">");
		w2_buf_append_str(out, visuals.data ? visuals.data : "");
		w2_buf_append_str(out, "</div>");
		if (label[0]) {
			w2_buf_append_str(out, "<span class=\"_label_1970w_247\">");
			w2_buf_append_html_esc(out, label);
			w2_buf_append_str(out, "</span>");
		}
		w2_buf_append_str(out, "</div>");
		w2_buf_free(&visuals);
		*has_controls_out = true;
	}
}

static void append_script_safe_json(w2_buf *out, const char *json) {
	if (!json) return;
	for (const char *p = json; *p; p++) {
		if (*p == '<') w2_buf_append_str(out, "\\u003c");
		else if (*p == '>') w2_buf_append_str(out, "\\u003e");
		else if (*p == '&') w2_buf_append_str(out, "\\u0026");
		else w2_buf_append_char(out, *p);
	}
}

static int render_404_page(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                           bool minted_seed, hw_app_http_resp *resp) {
	w2_buf html;
	if (load_template_buf(ctx, "404.html", &html)) {
		return serve_template_buf(ctx, req, routes, minted_seed, resp, 404, &html, false);
	}
	render_html_shell(ctx, req, routes, minted_seed, resp, 404, "Not Found",
	                  "<main><h1>Not Found</h1></main>", true, false);
	return 1;
}

static int render_hub_play(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                           bool minted_seed, const char *game_id, hw_app_http_resp *resp) {
	w2_buf game_json;
	w2_buf_init(&game_json);
	char name[256] = "", controls_raw[4096] = "[]";
	int frc = w2_theatre_fetch_game(ctx, game_id, routes, &game_json, name, sizeof(name),
	                                controls_raw, sizeof(controls_raw));
	if (frc < 0) {
		w2_buf_free(&game_json);
		return w2_resp_error(resp, 502, "Theatre database unavailable"), 1;
	}
	if (frc == 0) {
		w2_buf_free(&game_json);
		return render_404_page(ctx, req, routes, minted_seed, resp);
	}

	w2_buf html;
	if (!load_template_buf(ctx, "hub-play.html", &html)) {
		w2_buf body;
		w2_buf_init(&body);
		w2_buf_append_str(&body, "<main><iframe id=\"playerFrame\"></iframe><script id=\"gameData\" type=\"application/json\">");
		append_script_safe_json(&body, game_json.data ? game_json.data : "{}");
		w2_buf_append_str(&body, "</script></main>");
		w2_buf_free(&game_json);
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, name[0] ? name : "Play",
		                  body.data ? body.data : "", true, false);
		w2_buf_free(&body);
		return 1;
	}

	inject_theatre_search_count(ctx, &html);

	w2_buf esc_name;
	w2_buf_init(&esc_name);
	w2_buf_append_html_esc(&esc_name, name);
	buf_replace_all(&html, "__W2_GAME_NAME__", esc_name.data ? esc_name.data : "");
	w2_buf_free(&esc_name);

	/* Replace controls popup inner list and hide #openControls if controls is empty. */
	w2_buf ctrl_html;
	w2_buf_init(&ctrl_html);
	bool has_controls = false;
	render_controls_html(controls_raw, &ctrl_html, &has_controls);

	if (html.data) {
		const char *cp = strstr(html.data, "id=\"controlsPopup\">");
		if (cp) {
			const char *inner_open = strstr(cp, "<div class=\"_controls_1970w_41\">");
			const char *title_div = strstr(cp, "<div class=\"_title_1970w_67\">");
			if (inner_open && title_div && inner_open < title_div) {
				size_t start_off = (size_t)(inner_open + 32 - html.data);
				/* Strip the closing </div></div></div> right before _title_1970w_67. */
				size_t end_off = (size_t)(title_div - html.data);
				if (end_off >= 18) end_off -= 18;
				if (end_off >= start_off) {
					buf_replace_span(&html, start_off, end_off,
					                 ctrl_html.data ? ctrl_html.data : "", ctrl_html.len);
				}
			}
		}
		if (!has_controls) {
			const char *oc = strstr(html.data, "<div class=\"_button_1970w_116\" tabindex=\"0\" id=\"openControls\"");
			const char *fs = strstr(html.data, "<div class=\"_button_1970w_116\" id=\"openInFullscreen\"");
			if (oc && fs && oc < fs) {
				buf_replace_span(&html, (size_t)(oc - html.data), (size_t)(fs - html.data), "", 0);
			}
		}
	}
	w2_buf_free(&ctrl_html);

	/* Replace <script id="gameData" type="application/json">...</script>. */
	w2_buf safe_json;
	w2_buf_init(&safe_json);
	append_script_safe_json(&safe_json, game_json.data ? game_json.data : "{}");
	w2_buf_free(&game_json);
	(void)buf_replace_tag_inner(&html, "<script id=\"gameData\" type=\"application/json\">", "</script>",
	                            safe_json.data ? safe_json.data : "{}");
	w2_buf_free(&safe_json);

	return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
}

static int render_hub_category_page(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                                    bool minted_seed, const char *tpl_name, const char *cat_id,
                                    const char *cat_name, const char *search_q, hw_app_http_resp *resp) {
	int page_num = 1;
	char page_buf[32] = "";
	if (w2_query_get(req->query, "page", page_buf, sizeof(page_buf)) && page_buf[0]) {
		int p = atoi(page_buf);
		if (p >= 1) page_num = p;
	}
	int page_zero = page_num - 1;

	char sort_param[32] = "";
	(void)w2_query_get(req->query, "sort", sort_param, sizeof(sort_param));
	const char *norm_sort = NULL, *sort_label = NULL, *api_sort = NULL, *api_order = NULL;
	map_sort_param(sort_param, true, &norm_sort, &sort_label, &api_sort, &api_order);

	hw_app_pg_result res;
	if (w2_theatre_query_public(ctx, search_q, cat_id, search_q ? "relevance" : api_sort,
	                            search_q ? "desc" : api_order, 30, page_zero * 30, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable"), 1;
	}

	int64_t total = 0;
	if (res.row_count > 0) {
		const char *tot_s = w2_pg_val(&res, 0, 8);
		total = tot_s ? strtoll(tot_s, NULL, 10) : (int64_t)res.row_count;
	}
	int64_t max_page = (total <= 0) ? 0 : ((total - 1) / 30);
	int status = (search_q && res.row_count == 0) ? 404 : 200;

	w2_buf html;
	if (!load_template_buf(ctx, tpl_name, &html)) {
		w2_buf body;
		w2_buf_init(&body);
		w2_buf_append_str(&body, "<main><h1>");
		w2_buf_append_html_esc(&body, cat_name ? cat_name : (search_q ? search_q : "Arcade"));
		w2_buf_append_str(&body, "</h1><div id=\"theatreItems\">");
		for (size_t r = 0; r < res.row_count; r++) {
			append_theatre_item_html(&body, routes, w2_pg_val(&res, r, 0), w2_pg_val(&res, r, 1));
		}
		w2_pg_free(&res);
		w2_buf_append_str(&body, "</div></main>");
		render_html_shell(ctx, req, routes, minted_seed, resp, status,
		                  cat_name ? cat_name : "Arcade", body.data ? body.data : "", true, false);
		w2_buf_free(&body);
		return 1;
	}

	inject_theatre_search_count(ctx, &html);

	if (cat_id && strcmp(cat_id, "app") != 0 && cat_name) {
		w2_buf esc_cat, rep;
		w2_buf_init(&esc_cat);
		w2_buf_init(&rep);
		w2_buf_append_html_esc(&esc_cat, cat_name);

		w2_buf_appendf(&rep, "<title>%s</title>", esc_cat.data ? esc_cat.data : "");
		(void)buf_replace_first(&html, "<title>Action</title>", rep.data ? rep.data : "");

		w2_buf_free(&rep);
		w2_buf_init(&rep);
		w2_buf_appendf(&rep, "<meta name=\"description\" content=\"Find %s games on Holy Unblocker.\">",
		               esc_cat.data ? esc_cat.data : "");
		(void)buf_replace_first(&html, "<meta name=\"description\" content=\"Find Action games on Holy Unblocker.\">",
		                        rep.data ? rep.data : "");

		w2_buf_free(&rep);
		w2_buf_init(&rep);
		w2_buf_appendf(&rep, "<h1 class=\"_pageTitle_41id4_5 _sub_41id4_16\"><span>%s</span>",
		               esc_cat.data ? esc_cat.data : "");
		(void)buf_replace_first(&html, "<h1 class=\"_pageTitle_41id4_5 _sub_41id4_16\"><span>Action</span>",
		                        rep.data ? rep.data : "");

		w2_buf_free(&rep);
		w2_buf_free(&esc_cat);
	}

	if (search_q) {
		w2_buf esc_q;
		w2_buf_init(&esc_q);
		w2_buf_append_html_esc(&esc_q, search_q);
		buf_replace_all(&html, "__W2_QUERY__", esc_q.data ? esc_q.data : "");
		w2_buf_free(&esc_q);
	} else {
		update_theme_select(&html, "sort", sort_idx_for_value(norm_sort, true), sort_label);
	}

	w2_buf section;
	w2_buf_init(&section);
	w2_buf_append_str(&section, "<div class=\"_items_1iita_16\" id=\"theatreItems\"");
	if (cat_id && *cat_id) {
		w2_buf_append_str(&section, " data-category=\"");
		w2_buf_append_html_esc(&section, cat_id);
		w2_buf_append_char(&section, '"');
	}
	w2_buf_appendf(&section, " data-total=\"%lld\"", (long long)total);
	if (!search_q) {
		w2_buf_append_str(&section, " data-sort=\"");
		w2_buf_append_html_esc(&section, norm_sort);
		w2_buf_append_char(&section, '"');
	}
	w2_buf_appendf(&section, " data-page=\"%d\">", page_zero);
	for (size_t r = 0; r < res.row_count; r++) {
		append_theatre_item_html(&section, routes, w2_pg_val(&res, r, 0), w2_pg_val(&res, r, 1));
	}
	bool useless = (max_page == 0 || res.row_count == 0);
	w2_pg_free(&res);

	w2_buf_append_str(&section, "</div><div class=\"_pages_1iita_33\"");
	if (useless) w2_buf_append_str(&section, " data-useless=\"true\"");
	w2_buf_append_str(&section, " id=\"pages\"><div class=\"_button_1iita_41\" id=\"pageBack\"");
	if (page_zero == 0) w2_buf_append_str(&section, " data-disabled=\"true\"");
	w2_buf_append_str(
	    &section,
	    "><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\">"
	    "<path d=\"M15.41 7.41 14 6l-6 6 6 6 1.41-1.41L10.83 12z\"/></svg></div>"
	    "<div class=\"_button_1iita_41\" id=\"pageForward\"");
	if ((int64_t)page_zero >= max_page) w2_buf_append_str(&section, " data-disabled=\"true\"");
	w2_buf_append_str(
	    &section,
	    "><svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\">"
	    "<path d=\"M10 6 8.59 7.41 13.17 12l-4.58 4.59L10 18l6-6z\"/></svg></div></div>");

	if (html.data) {
		const char *ti = strstr(html.data, "<div class=\"_items_1iita_16\" id=\"theatreItems\"");
		const char *mend = ti ? strstr(ti, "</main>") : NULL;
		if (ti && mend) {
			buf_replace_span(&html, (size_t)(ti - html.data), (size_t)(mend - html.data),
			                 section.data ? section.data : "", section.len);
		}
	}
	w2_buf_free(&section);

	return serve_template_buf(ctx, req, routes, minted_seed, resp, status, &html, false);
}

static int render_hub_popular(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                              bool minted_seed, hw_app_http_resp *resp) {
	char sort_param[32] = "";
	(void)w2_query_get(req->query, "sort", sort_param, sizeof(sort_param));
	const char *norm_sort = NULL, *sort_label = NULL, *api_sort = NULL, *api_order = NULL;
	map_sort_param(sort_param, false, &norm_sort, &sort_label, &api_sort, &api_order);

	w2_buf sections;
	w2_buf_init(&sections);
	for (size_t c = 0; c < sizeof(K_HUB_CATEGORIES) / sizeof(K_HUB_CATEGORIES[0]); c++) {
		hw_app_pg_result res;
		if (w2_theatre_query_public(ctx, NULL, K_HUB_CATEGORIES[c].id, api_sort, api_order, 15, 0, &res) != 0) {
			w2_buf_free(&sections);
			return w2_resp_error(resp, 502, "Theatre database unavailable"), 1;
		}
		if (res.row_count > 0) {
			w2_buf_append_str(&sections, "<section class=\"_expand_1iita_13\"><div class=\"_name_1iita_24\"><h1>");
			w2_buf_append_html_esc(&sections, K_HUB_CATEGORIES[c].name);
			w2_buf_append_str(&sections, "</h1><a class=\"_themeLink_10tbo_5 _seeAll_1iita_87\" href=\"/hub/");
			w2_buf_append_html_esc(&sections, K_HUB_CATEGORIES[c].id);
			w2_buf_append_str(
			    &sections,
			    "\">See All<svg width=\"24\" height=\"24\" fill=\"none\" viewBox=\"0 0 24 24\">"
			    "<path d=\"m12 4-1.41 1.41L16.17 11H4v2h12.17l-5.58 5.59L12 20l8-8z\"/></svg>"
			    "</a></div><div class=\"_items_1iita_16 _flex_1iita_195\">");
			for (size_t r = 0; r < res.row_count; r++) {
				append_theatre_item_html(&sections, routes, w2_pg_val(&res, r, 0), w2_pg_val(&res, r, 1));
			}
			w2_buf_append_str(&sections, "</div></section>");
		}
		w2_pg_free(&res);
	}

	w2_buf html;
	if (!load_template_buf(ctx, "hub.html", &html)) {
		w2_buf body;
		w2_buf_init(&body);
		w2_buf_append_str(&body, "<main>");
		w2_buf_append_str(&body, sections.data ? sections.data : "");
		w2_buf_append_str(&body, "</main>");
		w2_buf_free(&sections);
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Popular Games",
		                  body.data ? body.data : "", true, false);
		w2_buf_free(&body);
		return 1;
	}

	inject_theatre_search_count(ctx, &html);
	update_theme_select(&html, "sort", sort_idx_for_value(norm_sort, false), sort_label);

	if (html.data) {
		const char *sec = strstr(html.data, "<section class=\"_expand_1iita_13\">");
		const char *mend = sec ? strstr(sec, "</main>") : NULL;
		if (sec && mend) {
			buf_replace_span(&html, (size_t)(sec - html.data), (size_t)(mend - html.data),
			                 sections.data ? sections.data : "", sections.len);
		}
	}
	w2_buf_free(&sections);

	return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
}

/* ---- SSRF-safe external HTTPS fetch (for /api/search & /api/cloakicon) ------------------------ */

static bool ends_with_ci_local(const char *s, const char *suf) {
	size_t sl = strlen(s), fl = strlen(suf);
	return sl >= fl && strcasecmp(s + sl - fl, suf) == 0;
}

static bool is_safe_external_host(const char *host) {
	if (!host || !*host) return false;
	if (strcasecmp(host, "localhost") == 0 || ends_with_ci_local(host, ".local") ||
	    ends_with_ci_local(host, ".internal")) {
		return false;
	}
	struct in_addr v4;
	if (inet_pton(AF_INET, host, &v4) == 1) {
		uint32_t ip = ntohl(v4.s_addr);
		if ((ip >> 24) == 10 || (ip >> 24) == 127 || (ip >> 24) == 0 ||
		    (ip >> 16) == 0xa9fe || (ip >> 16) == 0xc0a8 ||
		    (ip >= 0xac100000U && ip <= 0xac1fffffU)) {
			return false;
		}
	}
	struct in6_addr v6;
	if (inet_pton(AF_INET6, host, &v6) == 1) {
		static const uint8_t lo[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
		if (memcmp(&v6, lo, 16) == 0 || (v6.s6_addr[0] & 0xfe) == 0xfc ||
		    (v6.s6_addr[0] == 0xfe && (v6.s6_addr[1] & 0xc0) == 0x80)) {
			return false;
		}
	}
	return true;
}

static int fetch_https_get(const char *host, const char *path_and_query, w2_buf *body_out,
                           char *ctype_out, size_t ctype_cap) {
	if (!is_safe_external_host(host)) return -1;
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host, "443", &hints, &res) != 0 || !res) return -1;
	int fd = -1;
	for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0) continue;
		struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
		(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	if (fd < 0) return -1;

	SSL_CTX *sctx = SSL_CTX_new(TLS_client_method());
	if (!sctx) {
		close(fd);
		return -1;
	}
	SSL_CTX_set_default_verify_paths(sctx);
	SSL_CTX_set_verify(sctx, SSL_VERIFY_PEER, NULL);
	SSL *ssl = SSL_new(sctx);
	if (!ssl) {
		SSL_CTX_free(sctx);
		close(fd);
		return -1;
	}
	SSL_set_tlsext_host_name(ssl, host);
	SSL_set_fd(ssl, fd);
	if (SSL_connect(ssl) != 1) {
		SSL_free(ssl);
		SSL_CTX_free(sctx);
		close(fd);
		return -1;
	}
	char req_s[1024];
	int rn = snprintf(req_s, sizeof(req_s),
	                  "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: holyunblocker/1.0\r\nConnection: close\r\n\r\n",
	                  path_and_query, host);
	if (rn <= 0 || SSL_write(ssl, req_s, rn) <= 0) {
		SSL_free(ssl);
		SSL_CTX_free(sctx);
		close(fd);
		return -1;
	}
	w2_buf raw;
	w2_buf_init(&raw);
	char chunk[4096];
	while (raw.len < 2U * 1024U * 1024U) {
		int r = SSL_read(ssl, chunk, sizeof(chunk));
		if (r <= 0) break;
		w2_buf_append(&raw, chunk, (size_t)r);
	}
	SSL_shutdown(ssl);
	SSL_free(ssl);
	SSL_CTX_free(sctx);
	close(fd);

	const char *hdr_end = raw.data ? strstr(raw.data, "\r\n\r\n") : NULL;
	if (!hdr_end) {
		w2_buf_free(&raw);
		return -1;
	}
	if (ctype_out && ctype_cap > 0) {
		ctype_out[0] = '\0';
		const char *line = strstr(raw.data, "\r\n");
		while (line && line < hdr_end) {
			line += 2;
			const char *next = strstr(line, "\r\n");
			if (!next || next > hdr_end) break;
			if (strncasecmp(line, "Content-Type:", 13) == 0) {
				const char *v = line + 13;
				while (*v == ' ') v++;
				size_t vl = (size_t)(next - v);
				if (vl >= ctype_cap) vl = ctype_cap - 1;
				memcpy(ctype_out, v, vl);
				ctype_out[vl] = '\0';
				break;
			}
			line = next;
		}
	}
	const char *body = hdr_end + 4;
	w2_buf_append(body_out, body, raw.len - (size_t)(body - raw.data));
	w2_buf_free(&raw);
	return 0;
}

/* ---- /api/search & /api/cloakicon ------------------------------------------------------------ */

static int handle_api_search(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp) {
	if (!req->method || strcmp(req->method, "POST") != 0) {
		return w2_resp_error(resp, 405, "Method not allowed"), 1;
	}
	const char *ctype = w2_req_header(req, "Content-Type");
	char q[256] = "";
	if (!w2_form_get(req->body, req->body_len, ctype, "q", q, sizeof(q))) {
		return w2_resp_set_bytes(resp, 400, "text/plain; charset=utf-8", "'q' was not string", 18), 1;
	}
	char provider[32] = "ddg";
	(void)w2_form_get(req->body, req->body_len, ctype, "provider", provider, sizeof(provider));
	if (strcmp(provider, "bing") != 0 && strcmp(provider, "ddg") != 0) {
		return w2_resp_set_bytes(resp, 400, "text/plain; charset=utf-8",
		                         "'provider' was not one of 'bing', 'ddg'", 39),
		       1;
	}
	if (!ctx->cfg.upstream_fetch_enabled || !q[0]) {
		return w2_resp_json(resp, 200, "[]"), 1;
	}

	w2_buf enc_q, pq, fetched;
	w2_buf_init(&enc_q);
	w2_buf_init(&pq);
	w2_buf_init(&fetched);
	w2_url_encode(q, &enc_q);
	if (strcmp(provider, "ddg") == 0) {
		w2_buf_appendf(&pq, "/ac/?q=%s&kl=wt-wt", enc_q.data ? enc_q.data : "");
		if (fetch_https_get("duckduckgo.com", pq.data, &fetched, NULL, 0) == 0 && fetched.data) {
			w2_buf arr;
			w2_buf_init(&arr);
			w2_buf_append_char(&arr, '[');
			const char *p = fetched.data;
			bool first = true;
			while ((p = strstr(p, "\"phrase\"")) != NULL) {
				p += 8;
				while (*p == ' ' || *p == ':') p++;
				if (*p == '"') {
					p++;
					const char *s = p;
					while (*p && *p != '"') {
						if (*p == '\\' && p[1]) p++;
						p++;
					}
					char phrase[256];
					size_t plen = (size_t)(p - s);
					if (plen >= sizeof(phrase)) plen = sizeof(phrase) - 1;
					memcpy(phrase, s, plen);
					phrase[plen] = '\0';
					if (!first) w2_buf_append_char(&arr, ',');
					w2_buf_append_json_str(&arr, phrase);
					first = false;
				}
			}
			w2_buf_append_char(&arr, ']');
			w2_buf_free(&enc_q);
			w2_buf_free(&pq);
			w2_buf_free(&fetched);
			return w2_resp_json_buf(resp, 200, &arr), 1;
		}
	} else if (strcmp(provider, "bing") == 0) {
		w2_buf_appendf(&pq, "/AS/Suggestions?qry=%s&cvid=%%01", enc_q.data ? enc_q.data : "");
		if (fetch_https_get("www.bing.com", pq.data, &fetched, NULL, 0) == 0 && fetched.data) {
			w2_buf arr;
			w2_buf_init(&arr);
			w2_buf_append_char(&arr, '[');
			const char *p = fetched.data;
			bool first = true;
			while ((p = strstr(p, "sa_tm_text")) != NULL) {
				const char *gt = strchr(p, '>');
				if (!gt) break;
				gt++;
				const char *end = strchr(gt, '<');
				if (!end) break;
				char item[256];
				size_t ilen = (size_t)(end - gt);
				if (ilen >= sizeof(item)) ilen = sizeof(item) - 1;
				memcpy(item, gt, ilen);
				item[ilen] = '\0';
				if (ilen > 0) {
					if (!first) w2_buf_append_char(&arr, ',');
					w2_buf_append_json_str(&arr, item);
					first = false;
				}
				p = end;
			}
			w2_buf_append_char(&arr, ']');
			w2_buf_free(&enc_q);
			w2_buf_free(&pq);
			w2_buf_free(&fetched);
			return w2_resp_json_buf(resp, 200, &arr), 1;
		}
	}
	w2_buf_free(&enc_q);
	w2_buf_free(&pq);
	w2_buf_free(&fetched);
	return w2_resp_json(resp, 200, "[]"), 1;
}

static int handle_api_cloakicon(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp) {
	if (!req->query || !req->query[0]) {
		return w2_resp_set_bytes(resp, 404, "text/plain; charset=utf-8", "", 0), 1;
	}
	char url[1024];
	if (w2_url_decode(req->query, strlen(req->query), url, sizeof(url)) != 0 || !url[0]) {
		return w2_resp_set_bytes(resp, 404, "text/plain; charset=utf-8", "", 0), 1;
	}
	if (strncasecmp(url, "https://", 8) != 0) {
		return w2_resp_error(resp, 400, "Only https icon URLs allowed"), 1;
	}
	const char *hstart = url + 8;
	const char *slash = strchr(hstart, '/');
	char host[256];
	size_t hlen = slash ? (size_t)(slash - hstart) : strlen(hstart);
	if (hlen == 0 || hlen >= sizeof(host) || memchr(hstart, ':', hlen) != NULL) {
		return w2_resp_error(resp, 400, "Invalid icon host"), 1;
	}
	memcpy(host, hstart, hlen);
	host[hlen] = '\0';
	if (!is_safe_external_host(host)) {
		return w2_resp_error(resp, 403, "Blocked icon host"), 1;
	}
	if (!ctx->cfg.upstream_fetch_enabled) {
		return w2_resp_set_bytes(resp, 502, "text/plain; charset=utf-8", "", 0), 1;
	}
	w2_buf body;
	w2_buf_init(&body);
	char ctype[128] = "image/x-icon";
	if (fetch_https_get(host, slash ? slash : "/", &body, ctype, sizeof(ctype)) != 0) {
		w2_buf_free(&body);
		return w2_resp_set_bytes(resp, 502, "text/plain; charset=utf-8", "", 0), 1;
	}
	(void)w2_resp_add_header(resp, "Cache-Control: public, max-age=31536000");
	return w2_resp_set_buf(resp, 200, ctype[0] ? ctype : "application/octet-stream", &body), 1;
}

// ---- Admin auth HTML pages (/admin/login, /admin/signup, /admin/logout, /admin/theatre) ------

static int handle_admin_pages(const w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                              const w2_route_map *routes, bool minted_seed, hw_app_http_resp *resp) {
	const char *m = req->method ? req->method : "GET";
	if (strcmp(path, "/admin") == 0 || strcmp(path, "/admin/") == 0) {
		w2_user u;
		if (w2_resolve_user(ctx, req, &u) && u.admin && !u.banned) {
			return w2_resp_redirect(resp, 302, "/admin/theatre"), 1;
		}
		return w2_resp_redirect(resp, 302, "/admin/login"), 1;
	}

	if (strcmp(path, "/admin/logout") == 0) {
		w2_user u;
		if (w2_resolve_user(ctx, req, &u) && u.session_secret[0]) {
			const char *p[1] = {u.session_secret};
			hw_app_pg_result res;
			if (w2_pg_exec(ctx, "DELETE FROM session WHERE secret = $1", 1, p, &res) == 0) {
				w2_pg_free(&res);
			}
		}
		(void)w2_resp_add_header(resp,
		                         "Set-Cookie: session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0");
		return w2_resp_redirect(resp, 302, "/admin/login"), 1;
	}

	if (strcmp(path, "/admin/login") == 0) {
		w2_user u;
		if (w2_resolve_user(ctx, req, &u) && u.admin && !u.banned) {
			return w2_resp_redirect(resp, 302, "/admin/theatre"), 1;
		}
		bool can_signup = w2_can_bootstrap_admin(ctx);
		if (can_signup && strcmp(m, "POST") != 0) {
			return w2_resp_redirect(resp, 302, "/admin/signup"), 1;
		}
		char err_msg[256] = "";
		int status = 200;
		if (strcmp(m, "POST") == 0) {
			const char *ctype = w2_req_header(req, "Content-Type");
			char email[256] = "", password[256] = "";
			(void)w2_form_get(req->body, req->body_len, ctype, "email", email, sizeof(email));
			(void)w2_form_get(req->body, req->body_len, ctype, "password", password, sizeof(password));
			if (!email[0]) {
				snprintf(err_msg, sizeof(err_msg), "Please enter your email.");
				status = 401;
			} else if (!password[0]) {
				snprintf(err_msg, sizeof(err_msg), "Please enter your password.");
				status = 401;
			} else {
				const char *p[1] = {email};
				hw_app_pg_result res;
				if (w2_pg_exec(ctx,
				               "SELECT id, password_hash, admin, "
				               "EXISTS(SELECT 1 FROM ban b WHERE b.user_id = users.id AND (b.expires IS NULL OR b.expires > NOW())) "
				               "FROM users WHERE email = $1 LIMIT 1",
				               1, p, &res) != 0) {
					snprintf(err_msg, sizeof(err_msg), "An internal error occurred.");
					status = 500;
				} else if (res.row_count == 0 ||
				           !w2_scrypt_verify(password, w2_pg_val(&res, 0, 1))) {
					w2_pg_free(&res);
					snprintf(err_msg, sizeof(err_msg), "Incorrect email or password.");
					status = 401;
				} else {
					const char *uid_s = w2_pg_val(&res, 0, 0);
					const char *adm_s = w2_pg_val(&res, 0, 2);
					const char *ban_s = w2_pg_val(&res, 0, 3);
					bool is_adm = adm_s && (adm_s[0] == 't' || adm_s[0] == '1');
					bool is_ban = ban_s && (ban_s[0] == 't' || ban_s[0] == '1');
					char uid_copy[32];
					snprintf(uid_copy, sizeof(uid_copy), "%s", uid_s ? uid_s : "0");
					w2_pg_free(&res);
					if (!is_adm) {
						snprintf(err_msg, sizeof(err_msg), "This account is not an administrator.");
						status = 401;
					} else if (is_ban) {
						snprintf(err_msg, sizeof(err_msg), "This account is banned.");
						status = 401;
					} else {
						char secret[64];
						(void)w2_random_hex(16, secret, sizeof(secret));
						const char *ip = req->client_ip ? req->client_ip : "127.0.0.1";
						const char *sp[3] = {secret, ip, uid_copy};
						hw_app_pg_result sres;
						if (w2_pg_exec(ctx, "INSERT INTO session(secret, ip, user_id) VALUES($1,$2,$3)",
						               3, sp, &sres) == 0) {
							w2_pg_free(&sres);
							char ck[256];
							snprintf(ck, sizeof(ck),
							         "Set-Cookie: session=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=34560000%s",
							         secret, w2_is_https_req(req) ? "; Secure" : "");
							(void)w2_resp_add_header(resp, ck);
							return w2_resp_redirect(resp, 302, "/admin/theatre"), 1;
						}
						snprintf(err_msg, sizeof(err_msg), "Unable to create session.");
						status = 500;
					}
				}
			}
		}
		w2_buf body;
		w2_buf_init(&body);
		w2_buf_append_str(&body, "<main><form method=\"post\"><h1>Theatre Admin</h1>");
		if (err_msg[0]) {
			w2_buf_append_str(&body, "<p role=\"alert\">");
			w2_buf_append_html_esc(&body, err_msg);
			w2_buf_append_str(&body, "</p>");
		}
		w2_buf_append_str(&body,
		                  "<label>Email <input type=\"email\" name=\"email\" required></label>"
		                  "<label>Password <input type=\"password\" name=\"password\" required></label>"
		                  "<button type=\"submit\">Log in</button></form></main>");
		render_html_shell(ctx, req, routes, minted_seed, resp, status, "Theatre Admin Login",
		                  body.data ? body.data : "", true, true);
		w2_buf_free(&body);
		return 1;
	}

	if (strcmp(path, "/admin/signup") == 0) {
		w2_user u;
		if (w2_resolve_user(ctx, req, &u) && u.admin && !u.banned) {
			return w2_resp_redirect(resp, 302, "/admin/theatre"), 1;
		}
		if (!w2_can_bootstrap_admin(ctx)) {
			return w2_resp_redirect(resp, 302, "/admin/login"), 1;
		}
		char err_msg[256] = "";
		int status = 200;
		if (strcmp(m, "POST") == 0) {
			const char *ctype = w2_req_header(req, "Content-Type");
			char email[256] = "", password[256] = "";
			(void)w2_form_get(req->body, req->body_len, ctype, "email", email, sizeof(email));
			(void)w2_form_get(req->body, req->body_len, ctype, "password", password, sizeof(password));
			if (!strchr(email, '@') || strlen(password) < 6) {
				snprintf(err_msg, sizeof(err_msg), "Enter a valid email and password (6+ chars).");
				status = 400;
			} else {
				char pw_hash[200];
				if (w2_scrypt_hash(password, pw_hash, sizeof(pw_hash)) != 0) {
					snprintf(err_msg, sizeof(err_msg), "Password hash failed.");
					status = 500;
				} else {
					const char *ip = req->client_ip ? req->client_ip : "127.0.0.1";
					const char *up[3] = {email, pw_hash, ip};
					hw_app_pg_result ures;
					if (w2_pg_exec(ctx,
					               "INSERT INTO users(email, email_verified, password_hash, admin, signup_ip) "
					               "VALUES($1, true, $2, true, $3) RETURNING id",
					               3, up, &ures) != 0 ||
					    ures.row_count == 0) {
						w2_pg_free(&ures);
						snprintf(err_msg, sizeof(err_msg), "Unable to create admin account.");
						status = 400;
					} else {
						char uid_copy[32];
						snprintf(uid_copy, sizeof(uid_copy), "%s", w2_pg_val(&ures, 0, 0));
						w2_pg_free(&ures);
						char secret[64];
						(void)w2_random_hex(16, secret, sizeof(secret));
						const char *sp[3] = {secret, ip, uid_copy};
						hw_app_pg_result sres;
						if (w2_pg_exec(ctx, "INSERT INTO session(secret, ip, user_id) VALUES($1,$2,$3)",
						               3, sp, &sres) == 0) {
							w2_pg_free(&sres);
						}
						char ck[256];
						snprintf(ck, sizeof(ck),
						         "Set-Cookie: session=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=34560000%s",
						         secret, w2_is_https_req(req) ? "; Secure" : "");
						(void)w2_resp_add_header(resp, ck);
						return w2_resp_redirect(resp, 302, "/admin/theatre?welcome"), 1;
					}
				}
			}
		}
		w2_buf body;
		w2_buf_init(&body);
		w2_buf_append_str(&body, "<main><form method=\"post\"><h1>Create theatre admin</h1>");
		if (err_msg[0]) {
			w2_buf_append_str(&body, "<p role=\"alert\">");
			w2_buf_append_html_esc(&body, err_msg);
			w2_buf_append_str(&body, "</p>");
		}
		w2_buf_append_str(&body,
		                  "<label>Email <input type=\"email\" name=\"email\" required></label>"
		                  "<label>Password <input type=\"password\" name=\"password\" required></label>"
		                  "<button type=\"submit\">Create admin</button></form></main>");
		render_html_shell(ctx, req, routes, minted_seed, resp, status, "Create Theatre Admin",
		                  body.data ? body.data : "", true, true);
		w2_buf_free(&body);
		return 1;
	}

	if (strcmp(path, "/admin/theatre") == 0 || strncmp(path, "/admin/theatre/", 15) == 0) {
		w2_user u;
		if (!w2_resolve_user(ctx, req, &u)) {
			return w2_resp_redirect(resp, 302,
			                        w2_can_bootstrap_admin(ctx) ? "/admin/signup" : "/admin/login"),
			       1;
		}
		if (u.banned) return w2_resp_redirect(resp, 302, "/pro/ban"), 1;
		if (!u.admin) return w2_resp_redirect(resp, 302, "/admin/login"), 1;

		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Theatre Admin",
		                  "<main><h1>Theatre Admin</h1><p>API endpoint: <code>/api/theatre/</code>. "
		                  "<a href=\"/admin/logout\">Log out</a></p></main>",
		                  true, true);
		return 1;
	}

	return 0;
}

/* ---- Main site route dispatcher -------------------------------------------------------------- */

int w2_route_site(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                  const w2_route_map *routes, bool minted_seed, hw_app_http_resp *resp) {
	const char *m = req->method ? req->method : "GET";
	bool is_get_head = (strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0);

	/* Health & Config APIs */
	if (strcmp(path, "/api/status") == 0 || strcmp(path, "/healthz") == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		(void)w2_resp_add_header(resp, "Cache-Control: no-store");
		int64_t now_s = ctx->wall_sec ? ctx->wall_sec(ctx->clock_ud) : (int64_t)time(NULL);
		int64_t up = now_s - ctx->started_sec;
		if (up < 0) up = 0;
		char json[256];
		snprintf(json, sizeof(json),
		         "{\"ok\":true,\"app\":\"website2\",\"engine\":\"holywisp-c11\",\"uptime\":%lld,"
		         "\"requests\":%llu,\"wsConnections\":%llu}",
		         (long long)up, (unsigned long long)atomic_load(&ctx->requests),
		         (unsigned long long)atomic_load(&ctx->ws_connections));
		return w2_resp_json(resp, 200, json), 1;
	}

	if (strcmp(path, "/api/config") == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		(void)w2_resp_add_header(resp, "Cache-Control: public, max-age=60");
		w2_buf b;
		w2_buf_init(&b);
		w2_buf_append_str(&b, "{\"wisp\":");
		w2_buf_append_json_str(&b, ctx->cfg.wisp_url);
		w2_buf_append_str(&b, ",\"bare\":");
		w2_buf_append_json_str(&b, ctx->cfg.bare_url);
		w2_buf_append_str(&b, ",\"transport\":\"holywisp\",\"mainWebsite\":");
		w2_buf_append_json_str(&b, ctx->cfg.main_website);
		w2_buf_appendf(&b, ",\"accountsEnabled\":%s,\"engine\":\"holywisp-c11\"}",
		               ctx->cfg.accounts_enabled ? "true" : "false");
		return w2_resp_json_buf(resp, 200, &b), 1;
	}

	if (strcmp(path, "/api/search") == 0) return handle_api_search(ctx, req, resp);
	if (strcmp(path, "/api/cloakicon") == 0) return handle_api_cloakicon(ctx, req, resp);
	if (strcmp(path, "/api/bare") == 0 || strcmp(path, "/api/bare/") == 0 ||
	    strncmp(path, "/api/bare/", 10) == 0) {
		return w2_resp_error(resp, 501, "Bare transport is not enabled on this edge; use Epoxy (Wisp)"), 1;
	}
	if (strcmp(path, "/api/stripe") == 0 || strcmp(path, "/api/nowpayments") == 0) {
		return w2_resp_error(resp, 400, "Account system is disabled"), 1;
	}

	/* Site metadata endpoints */
	if (strcmp(path, "/ads.txt") == 0) {
		if (!w2_is_main_website(ctx, req) || !ctx->cfg.adsense_client[0]) {
			return w2_resp_set_bytes(resp, 200, "text/plain; charset=utf-8", "", 0), 1;
		}
		const char *pub = strncmp(ctx->cfg.adsense_client, "ca-", 3) == 0
		                      ? ctx->cfg.adsense_client + 3
		                      : ctx->cfg.adsense_client;
		char txt[256];
		int n = snprintf(txt, sizeof(txt), "google.com, %s, DIRECT, f08c47fec0942fa0\n", pub);
		return w2_resp_set_bytes(resp, 200, "text/plain; charset=utf-8", txt, (size_t)n), 1;
	}

	if (strcmp(path, "/manifest.json") == 0) {
		if (!w2_is_main_website(ctx, req)) {
			return w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0), 1;
		}
		static const char manifest[] =
		    "{\"name\":\"Holy Unblocker\",\"short_name\":\"Holy UB\",\"start_url\":\"/\","
		    "\"display\":\"standalone\",\"background_color\":\"#2e3440\",\"theme_color\":\"#2e3440\","
		    "\"description\":\"Holy Unblocker is a web proxy service with support for many sites.\","
		    "\"icons\":[{\"src\":\"/h.ico\",\"sizes\":\"32x32\",\"type\":\"image/vnd.microsoft.icon\"},"
		    "{\"src\":\"/favicon.svg\",\"sizes\":\"any\",\"type\":\"image/svg+xml\"},"
		    "{\"src\":\"/favicon-128.png\",\"sizes\":\"128x128\",\"type\":\"image/png\"}]}";
		return w2_resp_json(resp, 200, manifest), 1;
	}

	if (strcmp(path, "/robots.txt") == 0) {
		if (!w2_is_main_website(ctx, req)) {
			return w2_resp_set_bytes(resp, 200, "text/plain; charset=utf-8",
			                         "User-agent: *\nDisallow: /", 25),
			       1;
		}
		const char *host = (req->host && req->host[0]) ? req->host : ctx->cfg.main_website;
		w2_buf txt;
		w2_buf_init(&txt);
		w2_buf_appendf(&txt,
		               "User-agent: *\nAllow: /\nDisallow: /~/\nDisallow: /uv/\n"
		               "Disallow: %s\nDisallow: %s\nDisallow: /cdn/\nDisallow: /api/\n"
		               "Sitemap: https://%s/sitemap-index.xml",
		               routes->uv_service, routes->scram_service, host);
		return w2_resp_set_buf(resp, 200, "text/plain; charset=utf-8", &txt), 1;
	}

	// Redirects & disabled /pro/*
	if (strncmp(path, "/donate/", 8) == 0) {
		char loc[512];
		snprintf(loc, sizeof(loc), "/pro%s", path + 7);
		return w2_resp_redirect(resp, 301, loc), 1;
	}
	if (strncmp(path, "/sub/", 5) == 0) {
		char loc[512];
		snprintf(loc, sizeof(loc), "/pro%s", path + 4);
		return w2_resp_redirect(resp, 301, loc), 1;
	}
	if ((strcmp(path, "/pro") == 0 || strncmp(path, "/pro/", 5) == 0) && !ctx->cfg.accounts_enabled) {
		return w2_resp_set_bytes(resp, 400, "text/plain; charset=utf-8", "Account system is disabled", 26), 1;
	}

	/* Admin routes */
	if (strcmp(path, "/admin") == 0 || strncmp(path, "/admin/", 7) == 0) {
		return handle_admin_pages(ctx, req, path, routes, minted_seed, resp);
	}

	// Service worker registration rewrites for uvService / scramService / /register
	bool is_uv_reg = (strncmp(path, routes->uv_service, strlen(routes->uv_service)) == 0);
	bool is_sj_reg = (strncmp(path, routes->scram_service, strlen(routes->scram_service)) == 0);
	if (is_uv_reg || is_sj_reg || strcmp(path, "/register") == 0 || strcmp(path, "/register/") == 0) {
		const char *engine = NULL;
		if (is_uv_reg) engine = "uv";
		else if (is_sj_reg) engine = "sj";
		else if (req->query) {
			char dummy[64];
			if (w2_query_get(req->query, "uv", dummy, sizeof(dummy))) engine = "uv";
			else if (w2_query_get(req->query, "sj", dummy, sizeof(dummy))) engine = "sj";
		}
		if (!engine) {
			return w2_resp_set_bytes(resp, 404, "text/html; charset=utf-8", "", 0), 1;
		}
		w2_buf html;
		const char *tpl = strcmp(engine, "sj") == 0 ? "register-sj.html" : "register-uv.html";
		if (load_template_buf(ctx, tpl, &html)) {
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, true);
		}
		char body_html[256];
		snprintf(body_html, sizeof(body_html),
		         "<main class=\"padded\" data-register-engine=\"%s\">%s is loading...</main>",
		         engine, strcmp(engine, "sj") == 0 ? "Scramjet" : "Ultraviolet");
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Loading...", body_html, false, true);
		return 1;
	}

	/* Home & proxy pages */
	if (strcmp(path, "/") == 0) {
		char eng[16];
		decode_engine_cookie(req, eng, sizeof(eng));
		w2_buf html;
		if (load_template_buf(ctx, strcmp(eng, "sj") == 0 ? "index-sj.html" : "index.html", &html)) {
			inject_omnibox_settings(&html, req);
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Holy Unblocker",
		                  "<main><h1>Holy Unblocker</h1><div id=\"omnibox\"></div></main>", true, false);
		return 1;
	}
	if (strcmp(path, "/uv") == 0 || strcmp(path, "/uv/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "uv.html", &html)) {
			inject_omnibox_settings(&html, req);
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Proxy",
		                  "<main><h1>Ultraviolet</h1><div id=\"omnibox\" data-proxy-engine=\"uv\"></div></main>",
		                  true, false);
		return 1;
	}
	if (strcmp(path, "/sj") == 0 || strcmp(path, "/sj/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "sj.html", &html)) {
			inject_omnibox_settings(&html, req);
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Proxy",
		                  "<main><h1>Scramjet</h1><div id=\"omnibox\" data-proxy-engine=\"sj\"></div></main>",
		                  true, false);
		return 1;
	}
	if (strcmp(path, "/flash") == 0 || strcmp(path, "/flash/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "flash.html", &html)) {
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, true);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Flash Player",
		                  "<main><script src=\"/ruffle/ruffle.js\"></script></main>", false, true);
		return 1;
	}

	/* Static content Astro pages */
	static const struct {
		const char *route_path;
		const char *tpl;
		const char *fallback_title;
	} static_pages[] = {
	    {"/faq", "faq.html", "FAQ"},
	    {"/credits", "credits.html", "Credits"},
	    {"/contact", "contact.html", "Contact Us"},
	    {"/privacy", "privacy.html", "Privacy Policy"},
	    {"/terms", "terms.html", "Terms of Use"},
	    {"/cookies", "cookies.html", "Cookie Policy"},
	};
	for (size_t i = 0; i < sizeof(static_pages) / sizeof(static_pages[0]); i++) {
		size_t rlen = strlen(static_pages[i].route_path);
		if (strcmp(path, static_pages[i].route_path) == 0 ||
		    (strncmp(path, static_pages[i].route_path, rlen) == 0 && strcmp(path + rlen, "/") == 0)) {
			w2_buf html;
			if (load_template_buf(ctx, static_pages[i].tpl, &html)) {
				return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
			}
			render_html_shell(ctx, req, routes, minted_seed, resp, 200, static_pages[i].fallback_title,
			                  "<main></main>", true, false);
			return 1;
		}
	}
	if (strcmp(path, "/404") == 0 || strcmp(path, "/404/") == 0) {
		return render_404_page(ctx, req, routes, minted_seed, resp);
	}

	/* Hub / Arcade pages */
	if (strcmp(path, "/hub") == 0 || strcmp(path, "/hub/") == 0) {
		char v_tok[600] = "";
		if (w2_query_get(req->query, "v", v_tok, sizeof(v_tok))) {
			char game_id[128] = "";
			if (!w2_read_hu_launch_id(routes, v_tok, game_id, sizeof(game_id))) {
				return render_404_page(ctx, req, routes, minted_seed, resp);
			}
			return render_hub_play(ctx, req, routes, minted_seed, game_id, resp);
		}
		char q_val[256] = "";
		if (w2_query_get(req->query, "q", q_val, sizeof(q_val))) {
			return render_hub_category_page(ctx, req, routes, minted_seed, "hub-search.html", NULL, NULL,
			                                q_val, resp);
		}
		return render_hub_popular(ctx, req, routes, minted_seed, resp);
	}

	if (strncmp(path, "/hub/", 5) == 0) {
		const char *sub = path + 5;
		char id[128];
		size_t slen = strlen(sub);
		if (slen > 0 && sub[slen - 1] == '/') slen--;
		if (slen == 0) {
			return render_hub_popular(ctx, req, routes, minted_seed, resp);
		}
		if (slen >= sizeof(id) || memchr(sub, '/', slen) != NULL) {
			return render_404_page(ctx, req, routes, minted_seed, resp);
		}
		memcpy(id, sub, slen);
		id[slen] = '\0';

		if (strcmp(id, "all") == 0) {
			return render_hub_category_page(ctx, req, routes, minted_seed, "hub-all.html", NULL, "All Games",
			                                NULL, resp);
		}
		if (strcmp(id, "apps") == 0) {
			return render_hub_category_page(ctx, req, routes, minted_seed, "hub-apps.html", "app", "Apps",
			                                NULL, resp);
		}
		if (strcmp(id, "favorites") == 0) {
			w2_buf html;
			if (load_template_buf(ctx, "hub-favorites.html", &html)) {
				inject_theatre_search_count(ctx, &html);
				return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
			}
			render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Favorites",
			                  "<main><h1>Favorites</h1><div id=\"favoriteItems\"></div></main>", true, false);
			return 1;
		}
		const w2_hub_cat_def *cat = find_hub_category(id);
		if (cat) {
			return render_hub_category_page(ctx, req, routes, minted_seed, "hub-category.html", cat->id,
			                                cat->name, NULL, resp);
		}
		return render_hub_play(ctx, req, routes, minted_seed, id, resp);
	}

	/* Settings pages */
	if (strcmp(path, "/settings") == 0 || strcmp(path, "/settings/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "settings.html", &html)) {
			char tc[16] = "";
			bool night = w2_cookie_get(req, "theme", tc, sizeof(tc)) && strcmp(tc, "night") == 0;
			update_theme_select(&html, "themeSwitcher", night ? 1 : 0, night ? "Night" : "Day");
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "General Settings",
		                  "<main><h1>Settings</h1></main>", true, false);
		return 1;
	}
	if (strcmp(path, "/settings/tabcloak") == 0 || strcmp(path, "/settings/tabcloak/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "settings-tabcloak.html", &html)) {
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Tab Cloak Settings",
		                  "<main><h1>Tab Cloak</h1></main>", true, false);
		return 1;
	}
	if (strcmp(path, "/settings/uv") == 0 || strcmp(path, "/settings/uv/") == 0) {
		w2_buf html;
		if (load_template_buf(ctx, "settings-uv.html", &html)) {
			inject_settings_uv_selects(ctx, &html, req);
			return serve_template_buf(ctx, req, routes, minted_seed, resp, 200, &html, false);
		}
		render_html_shell(ctx, req, routes, minted_seed, resp, 200, "Proxy Settings",
		                  "<main><h1>Proxy Settings</h1></main>", true, false);
		return 1;
	}
	if (strncmp(path, "/settings/", 10) == 0) {
		return render_404_page(ctx, req, routes, minted_seed, resp);
	}

	return 0;
}
