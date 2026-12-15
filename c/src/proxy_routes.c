/*
 * proxy_routes.c - Config loading, proxy-build.json parsing, seed-derived routes, and HU HMAC tokens.
 */
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <openssl/evp.h>
#include <openssl/sha.h>

static bool parse_bool_env(const char *v, bool def) {
	if (!v || !*v) return def;
	if (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 ||
	    strcasecmp(v, "on") == 0) {
		return true;
	}
	if (strcmp(v, "0") == 0 || strcasecmp(v, "false") == 0 || strcasecmp(v, "no") == 0 ||
	    strcasecmp(v, "off") == 0) {
		return false;
	}
	return def;
}

static void apply_kv(w2_config *cfg, const char *k, const char *v) {
	if (strcmp(k, "dist") == 0 || strcmp(k, "dist_dir") == 0) {
		snprintf(cfg->dist_dir, sizeof(cfg->dist_dir), "%s", v);
	} else if (strcmp(k, "templates") == 0 || strcmp(k, "templates_dir") == 0) {
		snprintf(cfg->templates_dir, sizeof(cfg->templates_dir), "%s", v);
	} else if (strcmp(k, "server") == 0 || strcmp(k, "server_dir") == 0) {
		snprintf(cfg->server_dir, sizeof(cfg->server_dir), "%s", v);
	} else if (strcmp(k, "proxy_build") == 0 || strcmp(k, "proxy_build_file") == 0) {
		snprintf(cfg->proxy_build_file, sizeof(cfg->proxy_build_file), "%s", v);
	} else if (strcmp(k, "theatre") == 0 || strcmp(k, "theatre_dir") == 0) {
		snprintf(cfg->theatre_dir, sizeof(cfg->theatre_dir), "%s", v);
	} else if (strcmp(k, "public") == 0 || strcmp(k, "public_dir") == 0) {
		snprintf(cfg->public_dir, sizeof(cfg->public_dir), "%s", v);
	} else if (strcmp(k, "fg_dir") == 0) {
		snprintf(cfg->fg_dir, sizeof(cfg->fg_dir), "%s", v);
	} else if (strcmp(k, "fg_upstream") == 0) {
		snprintf(cfg->fg_upstream, sizeof(cfg->fg_upstream), "%s", v);
		cfg->fg_upstream_explicit = true;
	} else if (strcmp(k, "fg_upstream_host") == 0) {
		snprintf(cfg->fg_upstream_host, sizeof(cfg->fg_upstream_host), "%s", v);
		cfg->fg_upstream_explicit = true;
	} else if (strcmp(k, "host_cors") == 0) {
		cfg->host_cors = parse_bool_env(v, cfg->host_cors);
	} else if (strcmp(k, "main_website") == 0) {
		snprintf(cfg->main_website, sizeof(cfg->main_website), "%s", v);
	} else if (strcmp(k, "wisp") == 0 || strcmp(k, "wisp_url") == 0) {
		snprintf(cfg->wisp_url, sizeof(cfg->wisp_url), "%s", v);
	} else if (strcmp(k, "bare") == 0 || strcmp(k, "bare_url") == 0) {
		snprintf(cfg->bare_url, sizeof(cfg->bare_url), "%s", v);
	} else if (strcmp(k, "adsense") == 0 || strcmp(k, "adsense_client") == 0) {
		snprintf(cfg->adsense_client, sizeof(cfg->adsense_client), "%s", v);
	} else if (strcmp(k, "hat_badge") == 0) {
		snprintf(cfg->hat_badge, sizeof(cfg->hat_badge), "%s", v);
	} else if (strcmp(k, "admin_signup") == 0) {
		cfg->admin_signup_enabled = parse_bool_env(v, cfg->admin_signup_enabled);
	} else if (strcmp(k, "play_counting") == 0) {
		cfg->play_counting_enabled = parse_bool_env(v, cfg->play_counting_enabled);
	} else if (strcmp(k, "accounts") == 0) {
		cfg->accounts_enabled = parse_bool_env(v, cfg->accounts_enabled);
	} else if (strcmp(k, "tor") == 0) {
		cfg->tor_available = parse_bool_env(v, cfg->tor_available);
	} else if (strcmp(k, "upstream_fetch") == 0) {
		cfg->upstream_fetch_enabled = parse_bool_env(v, cfg->upstream_fetch_enabled);
	}
}

void w2_config_load(w2_config *cfg, const char *arg) {
	memset(cfg, 0, sizeof(*cfg));
	snprintf(cfg->dist_dir, sizeof(cfg->dist_dir), "%s",
	         getenv("WEBSITE2_DIST_DIR") ? getenv("WEBSITE2_DIST_DIR") : "/home/holy/website2/dist/client");
	snprintf(cfg->templates_dir, sizeof(cfg->templates_dir), "%s",
	         getenv("WEBSITE2_TEMPLATES_DIR") ? getenv("WEBSITE2_TEMPLATES_DIR") : "/srv/static/website2/templates");
	if (getenv("WEBSITE2_SERVER_DIR")) {
		snprintf(cfg->server_dir, sizeof(cfg->server_dir), "%s", getenv("WEBSITE2_SERVER_DIR"));
	}
	if (getenv("WEBSITE2_PROXY_BUILD_FILE")) {
		snprintf(cfg->proxy_build_file, sizeof(cfg->proxy_build_file), "%s", getenv("WEBSITE2_PROXY_BUILD_FILE"));
	}
	snprintf(cfg->theatre_dir, sizeof(cfg->theatre_dir), "%s",
	         getenv("WEBSITE2_THEATRE_DIR") ? getenv("WEBSITE2_THEATRE_DIR") : "/home/holy/theatre/public");
	if (getenv("WEBSITE2_PUBLIC_DIR")) {
		snprintf(cfg->public_dir, sizeof(cfg->public_dir), "%s", getenv("WEBSITE2_PUBLIC_DIR"));
	}
	if (getenv("WEBSITE2_FG_DIR")) {
		snprintf(cfg->fg_dir, sizeof(cfg->fg_dir), "%s", getenv("WEBSITE2_FG_DIR"));
	}
	const char *fg_up_env = getenv("WEBSITE2_FG_UPSTREAM");
	snprintf(cfg->fg_upstream, sizeof(cfg->fg_upstream), "%s",
	         fg_up_env ? fg_up_env : "https://pages.eli.gift/fg/");
	if (fg_up_env && fg_up_env[0]) cfg->fg_upstream_explicit = true;
	const char *fg_host_env = getenv("WEBSITE2_FG_UPSTREAM_HOST");
	if (fg_host_env && fg_host_env[0]) {
		snprintf(cfg->fg_upstream_host, sizeof(cfg->fg_upstream_host), "%s", fg_host_env);
		cfg->fg_upstream_explicit = true;
	}
	snprintf(cfg->main_website, sizeof(cfg->main_website), "%s",
	         getenv("WEBSITE2_MAIN_WEBSITE") ? getenv("WEBSITE2_MAIN_WEBSITE") : "holyunb.locker");
	snprintf(cfg->wisp_url, sizeof(cfg->wisp_url), "%s",
	         getenv("WEBSITE2_WISP_URL")
	             ? getenv("WEBSITE2_WISP_URL")
	             : "wss://holyunb.locker/wisp/1fb2cc913a3abf52fe568056d4e4a424/");
	snprintf(cfg->bare_url, sizeof(cfg->bare_url), "%s",
	         getenv("WEBSITE2_BARE_URL") ? getenv("WEBSITE2_BARE_URL") : "%{protocol}//%{host}/api/bare/");
	if (getenv("WEBSITE2_ADSENSE_CLIENT")) {
		snprintf(cfg->adsense_client, sizeof(cfg->adsense_client), "%s", getenv("WEBSITE2_ADSENSE_CLIENT"));
	}
	snprintf(cfg->hat_badge, sizeof(cfg->hat_badge), "%s",
	         getenv("WEBSITE2_HAT_BADGE") ? getenv("WEBSITE2_HAT_BADGE") : "dev");

	cfg->admin_signup_enabled = parse_bool_env(getenv("WEBSITE2_ADMIN_SIGNUP"), true);
	cfg->play_counting_enabled = parse_bool_env(getenv("WEBSITE2_PLAY_COUNTING"), true);
	cfg->accounts_enabled = parse_bool_env(getenv("WEBSITE2_ACCOUNTS_ENABLED"), false);
	cfg->tor_available = parse_bool_env(getenv("WEBSITE2_TOR_PROXY"), false);
	cfg->upstream_fetch_enabled = parse_bool_env(getenv("WEBSITE2_UPSTREAM_FETCH"), false);
	cfg->host_cors = parse_bool_env(getenv("WEBSITE2_HOST_CORS"), false);

	if (arg && *arg) {
		char *copy = strdup(arg);
		if (copy) {
			if (!strchr(copy, '=')) {
				snprintf(cfg->dist_dir, sizeof(cfg->dist_dir), "%s", copy);
			} else {
				char *p = copy;
				while (*p) {
					while (*p == ' ' || *p == '\t' || *p == ';') p++;
					if (!*p) break;
					char *sep = p;
					while (*sep && *sep != ' ' && *sep != '\t' && *sep != ';') sep++;
					if (*sep) *sep++ = '\0';
					char *eq = strchr(p, '=');
					if (eq) {
						*eq = '\0';
						apply_kv(cfg, p, eq + 1);
					}
					p = sep;
				}
			}
			free(copy);
		}
	}

	if (!cfg->server_dir[0]) {
		snprintf(cfg->server_dir, sizeof(cfg->server_dir), "%.1900s/../server", cfg->dist_dir);
	}
	if (!cfg->proxy_build_file[0]) {
		snprintf(cfg->proxy_build_file, sizeof(cfg->proxy_build_file), "%.1900s/proxy-build.json", cfg->server_dir);
	}
}

static char *read_small_file(const char *path, size_t max_bytes, size_t *len_out) {
	struct stat st;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (size_t)st.st_size > max_bytes) {
		return NULL;
	}
	FILE *fp = fopen(path, "rb");
	if (!fp) return NULL;
	size_t sz = (size_t)st.st_size;
	char *buf = malloc(sz + 1);
	if (!buf) {
		fclose(fp);
		return NULL;
	}
	size_t n = sz > 0 ? fread(buf, 1, sz, fp) : 0;
	fclose(fp);
	if (n != sz) {
		free(buf);
		return NULL;
	}
	buf[sz] = '\0';
	if (len_out) *len_out = sz;
	return buf;
}

static void parse_build_files_obj(const char *raw_obj, w2_proxy_build *b) {
	const char *p = raw_obj;
	while (*p && *p != '{') p++;
	if (*p != '{') return;
	p++;
	while (*p) {
		while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
		if (!*p || *p == '}') break;
		if (*p != '"') break;
		p++;
		char k[128];
		size_t ki = 0;
		while (*p && *p != '"' && ki + 1 < sizeof(k)) {
			if (*p == '\\' && p[1]) p++;
			k[ki++] = *p++;
		}
		k[ki] = '\0';
		if (*p == '"') p++;
		while (*p && (*p == ' ' || *p == ':')) p++;
		if (*p != '"') break;
		p++;
		char v[128];
		size_t vi = 0;
		while (*p && *p != '"' && vi + 1 < sizeof(v)) {
			if (*p == '\\' && p[1]) p++;
			v[vi++] = *p++;
		}
		v[vi] = '\0';
		if (*p == '"') p++;
		if (b->file_count < W2_MAX_BUILD_FILES) {
			snprintf(b->files[b->file_count].public_path, sizeof(b->files[0].public_path), "%s", k);
			snprintf(b->files[b->file_count].hashed_path, sizeof(b->files[0].hashed_path), "%s", v);
			b->file_count++;
		}
	}
}

int w2_load_proxy_build(w2_ctx *ctx) {
	w2_proxy_build nb;
	memset(&nb, 0, sizeof(nb));
	size_t flen = 0;
	char *json = read_small_file(ctx->cfg.proxy_build_file, 262144, &flen);
	if (!json) {
		pthread_rwlock_wrlock(&ctx->lock);
		ctx->build = nb;
		pthread_rwlock_unlock(&ctx->lock);
		return -1;
	}
	if (!w2_json_validate((const uint8_t *)json, flen)) {
		free(json);
		return -1;
	}
	(void)w2_json_get_str((const uint8_t *)json, flen, "seed", nb.seed, sizeof(nb.seed));
	char sw_rel[256] = "", bs_rel[256] = "";
	(void)w2_json_get_str((const uint8_t *)json, flen, "serviceWorker", sw_rel, sizeof(sw_rel));
	(void)w2_json_get_str((const uint8_t *)json, flen, "bootstrap", bs_rel, sizeof(bs_rel));
	if (sw_rel[0]) {
		snprintf(nb.service_worker, sizeof(nb.service_worker), "%s/%s", ctx->cfg.server_dir, sw_rel);
	}
	if (bs_rel[0]) {
		snprintf(nb.bootstrap, sizeof(nb.bootstrap), "%s/%s", ctx->cfg.server_dir, bs_rel);
	}
	char *files_raw = malloc(flen + 1);
	if (files_raw) {
		if (w2_json_get_raw((const uint8_t *)json, flen, "files", files_raw, flen + 1) == 1) {
			parse_build_files_obj(files_raw, &nb);
		}
		free(files_raw);
	}
	free(json);
	nb.loaded = (nb.seed[0] != '\0');
	pthread_rwlock_wrlock(&ctx->lock);
	ctx->build = nb;
	pthread_rwlock_unlock(&ctx->lock);
	return nb.loaded ? 0 : -1;
}

void w2_discover_astro_assets(w2_ctx *ctx) {
	char astro_dir[W2_MAX_PATH];
	snprintf(astro_dir, sizeof(astro_dir), "%.3900s/_astro", ctx->cfg.dist_dir);
	DIR *d = opendir(astro_dir);
	if (!d) return;
	pthread_rwlock_wrlock(&ctx->lock);
	ctx->astro_css_count = 0;
	struct dirent *ent;
	while ((ent = readdir(d)) != NULL) {
		size_t nlen = strlen(ent->d_name);
		if (nlen > 4 && nlen < 110 && strcmp(ent->d_name + nlen - 4, ".css") == 0) {
			if (ctx->astro_css_count < 16) {
				snprintf(ctx->astro_css[ctx->astro_css_count++], 128, "/_astro/%.110s", ent->d_name);
			}
		}
	}
	pthread_rwlock_unlock(&ctx->lock);
	closedir(d);
}

static void free_template_array(w2_template_entry *arr, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(arr[i].html);
		arr[i].html = NULL;
		arr[i].len = 0;
	}
}

void w2_free_templates(w2_ctx *ctx) {
	if (!ctx) return;
	pthread_rwlock_wrlock(&ctx->lock);
	free_template_array(ctx->templates, ctx->template_count);
	ctx->template_count = 0;
	pthread_rwlock_unlock(&ctx->lock);
}

int w2_load_templates(w2_ctx *ctx) {
	if (!ctx || !ctx->cfg.templates_dir[0]) return -1;
	DIR *d = opendir(ctx->cfg.templates_dir);
	if (!d) return -1;

	w2_template_entry loaded[W2_MAX_TEMPLATES];
	memset(loaded, 0, sizeof(loaded));
	size_t count = 0;

	struct dirent *ent;
	while ((ent = readdir(d)) != NULL && count < W2_MAX_TEMPLATES) {
		size_t nlen = strlen(ent->d_name);
		if (nlen <= 5 || nlen >= sizeof(loaded[0].name)) continue;
		if (strcmp(ent->d_name + nlen - 5, ".html") != 0) continue;
		if (ent->d_name[0] == '.') continue;

		char full[W2_MAX_PATH];
		if (snprintf(full, sizeof(full), "%.3900s/%.60s", ctx->cfg.templates_dir, ent->d_name) >=
		    (int)sizeof(full)) {
			continue;
		}
		size_t flen = 0;
		char *html = read_small_file(full, 2U * 1024U * 1024U, &flen);
		if (!html) continue;

		snprintf(loaded[count].name, sizeof(loaded[count].name), "%.63s", ent->d_name);
		loaded[count].html = html;
		loaded[count].len = flen;
		count++;
	}
	closedir(d);

	pthread_rwlock_wrlock(&ctx->lock);
	free_template_array(ctx->templates, ctx->template_count);
	memcpy(ctx->templates, loaded, count * sizeof(w2_template_entry));
	ctx->template_count = count;
	pthread_rwlock_unlock(&ctx->lock);
	return count > 0 ? 0 : -1;
}

char *w2_dup_template(const w2_ctx *ctx, const char *name, size_t *len_out) {
	if (!ctx || !name) return NULL;
	char *copy = NULL;
	size_t len = 0;
	pthread_rwlock_rdlock((pthread_rwlock_t *)&ctx->lock);
	for (size_t i = 0; i < ctx->template_count; i++) {
		if (strcmp(ctx->templates[i].name, name) == 0 && ctx->templates[i].html) {
			len = ctx->templates[i].len;
			copy = malloc(len + 1);
			if (copy) {
				memcpy(copy, ctx->templates[i].html, len);
				copy[len] = '\0';
			}
			break;
		}
	}
	pthread_rwlock_unlock((pthread_rwlock_t *)&ctx->lock);
	if (len_out) *len_out = copy ? len : 0;
	return copy;
}

static void compute_segment(const char *seed, const char *label, char out[9]) {
	char msg[512];
	int n = snprintf(msg, sizeof(msg), "%s:%s", seed, label);
	if (n < 0) n = 0;
	uint8_t digest[32];
	(void)w2_sha256(msg, (size_t)n, digest);
	char b64[64];
	if (w2_base64url_encode(digest, sizeof(digest), b64, sizeof(b64)) >= 8) {
		memcpy(out, b64, 8);
		out[8] = '\0';
	} else {
		snprintf(out, 9, "00000000");
	}
}

static bool is_leak_word(const char *part) {
	static const char *const words[] = {
	    "uv",       "sj",      "scram",   "scramjet", "ultraviolet", "wisp",    "bare",     "epoxy",
	    "libcurl",  "baremux", "baremod", "mux",      "rewriterwasm", "mercury", "titanium", "tomp",
	};
	for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
		if (strcmp(part, words[i]) == 0) return true;
	}
	return false;
}

static bool ident_has_leak_word(const char *name) {
	size_t n = strlen(name);
	size_t i = 0;
	while (i < n) {
		char part[64];
		size_t p = 0;
		while (i < n && (name[i] == '_' || name[i] == '$' || (name[i] >= '0' && name[i] <= '9'))) i++;
		if (i >= n) break;
		while (i < n && p + 1 < sizeof(part)) {
			char c = name[i];
			if (c == '_' || c == '$' || (c >= '0' && c <= '9')) break;
			if (p > 0) {
				bool prev_lower = (name[i - 1] >= 'a' && name[i - 1] <= 'z');
				bool cur_upper = (c >= 'A' && c <= 'Z');
				bool next_lower = (i + 1 < n && name[i + 1] >= 'a' && name[i + 1] <= 'z');
				bool prev_upper = (name[i - 1] >= 'A' && name[i - 1] <= 'Z');
				if ((prev_lower && cur_upper) || (prev_upper && cur_upper && next_lower)) break;
			}
			part[p++] = (char)tolower((unsigned char)c);
			i++;
		}
		part[p] = '\0';
		if (p > 0 && is_leak_word(part)) return true;
	}
	return false;
}

static void draw_identifier(const char *seed, const char *label, size_t length, char *out, size_t cap) {
	static const char charset[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
	uint8_t digest[64];
	char msg[512];
	int n = snprintf(msg, sizeof(msg), "%s:global:%s", seed, label);
	if (n < 0) n = 0;
	(void)SHA512((const unsigned char *)msg, (size_t)n, digest);
	size_t o = 0;
	size_t off = 0;
	while (o < length && o + 1 < cap) {
		if (off >= sizeof(digest)) {
			uint8_t extra[64];
			int en = snprintf(msg, sizeof(msg), "%s:global:%s:%zu", seed, label, o);
			if (en < 0) en = 0;
			(void)SHA512((const unsigned char *)msg, (size_t)en, extra);
			for (size_t i = 0; i < sizeof(extra) && o < length && o + 1 < cap; i++) {
				out[o++] = charset[extra[i] % 52U];
			}
			break;
		}
		out[o++] = charset[digest[off++] % 52U];
	}
	out[o] = '\0';
}

static void global_identifier(const char *seed, const char *label, char *out, size_t cap) {
	size_t length = strlen(label);
	for (unsigned attempt = 0; attempt < 128; attempt++) {
		char lbl[256];
		if (attempt == 0) {
			snprintf(lbl, sizeof(lbl), "%s", label);
		} else {
			snprintf(lbl, sizeof(lbl), "%s:redraw:%u", label, attempt);
		}
		draw_identifier(seed, lbl, length, out, cap);
		if (!ident_has_leak_word(out)) return;
	}
}

static void build_hu_path(const char *seed, const char *label, char *out, size_t cap) {
	char l1[64], l2[64], s1[9], s2[9];
	snprintf(l1, sizeof(l1), "hu:%s:a", label);
	snprintf(l2, sizeof(l2), "hu:%s:b", label);
	compute_segment(seed, l1, s1);
	compute_segment(seed, l2, s2);
	snprintf(out, cap, "/cdn/%s/%s", s1, s2);
}

static const char *find_build_hashed(const w2_proxy_build *b, const char *public_path) {
	if (!b || !b->loaded) return NULL;
	for (size_t i = 0; i < b->file_count; i++) {
		if (strcmp(b->files[i].public_path, public_path) == 0) return b->files[i].hashed_path;
	}
	return NULL;
}

static void derive_asset_path(const w2_proxy_build *b, const char *seed, const char *public_path,
                              const char *ext, char *out, size_t cap) {
	const char *mapped = find_build_hashed(b, public_path);
	if (mapped) {
		snprintf(out, cap, "%s", mapped);
		return;
	}
	char label[256], seg[9];
	snprintf(label, sizeof(label), "2026-06-headers-v2:asset:%s", public_path);
	compute_segment(seed, label, seg);
	snprintf(out, cap, "/_astro/%s%s", seg, ext);
}

void w2_route_map_build(const w2_ctx *ctx, const char *seed, w2_route_map *out) {
	memset(out, 0, sizeof(*out));
	const char *norm_seed = (seed && *seed) ? seed : "default";
	w2_proxy_build b_copy;
	pthread_rwlock_rdlock((pthread_rwlock_t *)&ctx->lock);
	b_copy = ctx->build;
	pthread_rwlock_unlock((pthread_rwlock_t *)&ctx->lock);

	if (b_copy.loaded && b_copy.seed[0]) norm_seed = b_copy.seed;
	snprintf(out->seed, sizeof(out->seed), "%s", norm_seed);

	char seg[9];
	compute_segment(norm_seed, "service-worker", seg);
	snprintf(out->service_worker, sizeof(out->service_worker), "/_astro/%s.js", seg);
	compute_segment(norm_seed, "uv-service", seg);
	snprintf(out->uv_service, sizeof(out->uv_service), "/_astro/%s.js/", seg);
	compute_segment(norm_seed, "scram-service", seg);
	snprintf(out->scram_service, sizeof(out->scram_service), "/_astro/%s.js/", seg);
	snprintf(out->register_uv, sizeof(out->register_uv), "/register?uv");
	snprintf(out->register_sj, sizeof(out->register_sj), "/register?sj");

	build_hu_path(norm_seed, "query", out->query_path, sizeof(out->query_path));
	build_hu_path(norm_seed, "game", out->game_path, sizeof(out->game_path));
	build_hu_path(norm_seed, "play", out->play_path, sizeof(out->play_path));
	char player_base[112];
	build_hu_path(norm_seed, "player", player_base, sizeof(player_base));
	snprintf(out->player_path, sizeof(out->player_path), "%s.html", player_base);
	snprintf(out->launch_base, sizeof(out->launch_base), "/hub/");
	build_hu_path(norm_seed, "webretro", out->webretro_path, sizeof(out->webretro_path));
	char asset_base[112], image_base[112];
	build_hu_path(norm_seed, "asset", asset_base, sizeof(asset_base));
	build_hu_path(norm_seed, "image", image_base, sizeof(image_base));
	snprintf(out->asset_prefix, sizeof(out->asset_prefix), "%s/", asset_base);
	snprintf(out->image_prefix, sizeof(out->image_prefix), "%s/", image_base);

	derive_asset_path(&b_copy, norm_seed, "/baremux/index.js", ".js", out->baremux_index, sizeof(out->baremux_index));
	derive_asset_path(&b_copy, norm_seed, "/baremux/worker.js", ".js", out->baremux_worker, sizeof(out->baremux_worker));
	derive_asset_path(&b_copy, norm_seed, "/baremod/index.mjs", ".mjs", out->baremod_index, sizeof(out->baremod_index));
	derive_asset_path(&b_copy, norm_seed, "/epoxy/index.mjs", ".mjs", out->epoxy_index, sizeof(out->epoxy_index));
	derive_asset_path(&b_copy, norm_seed, "/libcurl/index.mjs", ".mjs", out->libcurl_index, sizeof(out->libcurl_index));
	derive_asset_path(&b_copy, norm_seed, "/uv/uv.bundle.js", ".js", out->uv_bundle, sizeof(out->uv_bundle));
	derive_asset_path(&b_copy, norm_seed, "/uv/uv.config.js", ".js", out->uv_config, sizeof(out->uv_config));
	derive_asset_path(&b_copy, norm_seed, "/uv/uv.handler.js", ".js", out->uv_handler, sizeof(out->uv_handler));
	derive_asset_path(&b_copy, norm_seed, "/uv/uv.client.js", ".js", out->uv_client, sizeof(out->uv_client));
	derive_asset_path(&b_copy, norm_seed, "/uv/uv.sw.js", ".js", out->uv_sw, sizeof(out->uv_sw));
	derive_asset_path(&b_copy, norm_seed, "/scram/scramjet.js", ".js", out->sj_js, sizeof(out->sj_js));
	derive_asset_path(&b_copy, norm_seed, "/scram/scramjet.wasm", ".wasm", out->sj_wasm, sizeof(out->sj_wasm));
	derive_asset_path(&b_copy, norm_seed, "/scramjet/controller.api.js", ".js", out->sj_ctrl_api,
	                  sizeof(out->sj_ctrl_api));
	derive_asset_path(&b_copy, norm_seed, "/scramjet/controller.inject.js", ".js", out->sj_ctrl_inject,
	                  sizeof(out->sj_ctrl_inject));
	derive_asset_path(&b_copy, norm_seed, "/scramjet/controller.sw.js", ".js", out->sj_ctrl_sw,
	                  sizeof(out->sj_ctrl_sw));
	global_identifier(norm_seed, "scramjetPath", out->sj_path_key, sizeof(out->sj_path_key));
}

static int make_hu_token(const char *seed, const char *label, const char *value, char *out, size_t cap) {
	size_t vlen = strlen(value);
	char payload[512];
	if (w2_base64url_encode((const uint8_t *)value, vlen, payload, sizeof(payload)) < 0) return -1;
	char msg[600];
	int mn = snprintf(msg, sizeof(msg), "hu:%s:%s", label, value);
	if (mn < 0 || (size_t)mn >= sizeof(msg)) return -1;
	uint8_t mac[32];
	if (w2_hmac_sha256(seed, msg, (size_t)mn, mac) != 0) return -1;
	char sig[64];
	if (w2_base64url_encode(mac, sizeof(mac), sig, sizeof(sig)) < 16) return -1;
	sig[16] = '\0';
	int n = snprintf(out, cap, "%s.%s", payload, sig);
	return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

static bool read_hu_token(const char *seed, const char *label, const char *token, char *out, size_t cap) {
	if (!seed || !label || !token || !out || cap == 0) return false;
	const char *dot = strchr(token, '.');
	if (!dot || dot == token) return false;
	const char *sig = dot + 1;
	if (strlen(sig) != 16) return false;

	uint8_t decoded[512];
	size_t dlen = 0;
	if (w2_base64url_decode(token, (size_t)(dot - token), decoded, sizeof(decoded) - 1, &dlen) != 0) {
		return false;
	}
	decoded[dlen] = '\0';
	if (strlen((const char *)decoded) != dlen) return false; /* Reject NUL bytes */

	char msg[600];
	int mn = snprintf(msg, sizeof(msg), "hu:%s:%s", label, (const char *)decoded);
	if (mn < 0 || (size_t)mn >= sizeof(msg)) return false;
	uint8_t mac[32];
	if (w2_hmac_sha256(seed, msg, (size_t)mn, mac) != 0) return false;
	char expected[64];
	if (w2_base64url_encode(mac, sizeof(mac), expected, sizeof(expected)) < 16) return false;
	if (!w2_ct_equal(sig, 16, expected, 16)) return false;
	if (dlen >= cap) return false;
	memcpy(out, decoded, dlen + 1);
	return true;
}

int w2_create_hu_image_path(const w2_route_map *r, const char *id, char *out, size_t cap) {
	char tok[600];
	if (make_hu_token(r->seed, "image", id, tok, sizeof(tok)) != 0) return -1;
	int n = snprintf(out, cap, "%s%s.webp", r->image_prefix, tok);
	return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int w2_create_hu_launch_path(const w2_route_map *r, const char *id, char *out, size_t cap) {
	char tok[600];
	if (make_hu_token(r->seed, "launch", id, tok, sizeof(tok)) != 0) return -1;
	w2_buf enc;
	w2_buf_init(&enc);
	w2_url_encode(tok, &enc);
	int n = snprintf(out, cap, "%s?v=%s", r->launch_base, enc.data ? enc.data : "");
	w2_buf_free(&enc);
	return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int w2_create_hu_asset_path(const w2_route_map *r, const char *src, char *out, size_t cap) {
	char tok[600];
	if (make_hu_token(r->seed, "asset", src, tok, sizeof(tok)) != 0) return -1;
	size_t slen = strlen(src);
	bool trailing = (slen > 0 && src[slen - 1] == '/');
	int n = snprintf(out, cap, "%s%s%s", r->asset_prefix, tok, trailing ? "/" : "");
	return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

bool w2_read_hu_launch_id(const w2_route_map *r, const char *token, char *out, size_t cap) {
	return read_hu_token(r->seed, "launch", token, out, cap);
}

bool w2_read_hu_asset_value(const w2_route_map *r, const char *pathname, char *out, size_t cap) {
	size_t plen = strlen(r->asset_prefix);
	if (strncmp(pathname, r->asset_prefix, plen) != 0) return false;
	const char *rem = pathname + plen;
	const char *slash = strchr(rem, '/');
	char tok[600];
	size_t tlen = slash ? (size_t)(slash - rem) : strlen(rem);
	if (tlen == 0 || tlen >= sizeof(tok)) return false;
	memcpy(tok, rem, tlen);
	tok[tlen] = '\0';
	char base_val[512];
	if (!read_hu_token(r->seed, "asset", tok, base_val, sizeof(base_val))) return false;
	if (!slash || slash[1] == '\0') {
		snprintf(out, cap, "%s", base_val);
		return true;
	}
	size_t blen = strlen(base_val);
	if (blen == 0 || base_val[blen - 1] != '/') return false;
	int n = snprintf(out, cap, "%s%s", base_val, slash + 1);
	return n > 0 && (size_t)n < cap;
}

bool w2_read_hu_image_id(const w2_route_map *r, const char *pathname, char *out, size_t cap) {
	size_t plen = strlen(r->image_prefix);
	if (strncmp(pathname, r->image_prefix, plen) != 0) return false;
	const char *rem = pathname + plen;
	size_t rlen = strlen(rem);
	char tok[600];
	if (rlen > 5 && strcmp(rem + rlen - 5, ".webp") == 0) {
		rlen -= 5;
	}
	if (rlen == 0 || rlen >= sizeof(tok)) return false;
	memcpy(tok, rem, rlen);
	tok[rlen] = '\0';
	return read_hu_token(r->seed, "image", tok, out, cap);
}

void w2_resolve_request_seed(const w2_ctx *ctx, const hw_app_http_req *req, char *seed_out, size_t cap,
                             bool *minted_out) {
	if (minted_out) *minted_out = false;
	pthread_rwlock_rdlock((pthread_rwlock_t *)&ctx->lock);
	bool has_build = ctx->build.loaded && ctx->build.seed[0] != '\0';
	char build_seed[128];
	snprintf(build_seed, sizeof(build_seed), "%s", ctx->build.seed);
	pthread_rwlock_unlock((pthread_rwlock_t *)&ctx->lock);

	if (has_build) {
		snprintf(seed_out, cap, "%s", build_seed);
		return;
	}
	if (w2_cookie_get(req, "re", seed_out, cap) && seed_out[0]) {
		return;
	}
	if (w2_random_hex(24, seed_out, cap) == 0) {
		if (minted_out) *minted_out = true;
	} else {
		snprintf(seed_out, cap, "default");
	}
}

const char *w2_lookup_build_file(const w2_proxy_build *b, const char *hashed_path) {
	if (!b || !b->loaded || !hashed_path) return NULL;
	for (size_t i = 0; i < b->file_count; i++) {
		if (strcmp(b->files[i].hashed_path, hashed_path) == 0) return b->files[i].public_path;
	}
	return NULL;
}

void w2_serialize_proxy_routes(const w2_route_map *r, w2_buf *out) {
	w2_buf_append_str(out, "{\"paths\":{\"serviceWorker\":");
	w2_buf_append_json_str(out, r->service_worker);
	w2_buf_append_str(out, ",\"uvService\":");
	w2_buf_append_json_str(out, r->uv_service);
	w2_buf_append_str(out, ",\"scramService\":");
	w2_buf_append_json_str(out, r->scram_service);
	w2_buf_append_str(out, ",\"registerUV\":");
	w2_buf_append_json_str(out, r->register_uv);
	w2_buf_append_str(out, ",\"registerSJ\":");
	w2_buf_append_json_str(out, r->register_sj);

	w2_buf_append_str(out, "},\"assets\":{\"baremuxIndex\":");
	w2_buf_append_json_str(out, r->baremux_index);
	w2_buf_append_str(out, ",\"baremuxWorker\":");
	w2_buf_append_json_str(out, r->baremux_worker);
	w2_buf_append_str(out, ",\"baremodIndex\":");
	w2_buf_append_json_str(out, r->baremod_index);
	w2_buf_append_str(out, ",\"epoxyIndex\":");
	w2_buf_append_json_str(out, r->epoxy_index);
	w2_buf_append_str(out, ",\"libcurlIndex\":");
	w2_buf_append_json_str(out, r->libcurl_index);
	w2_buf_append_str(out, ",\"uvBundle\":");
	w2_buf_append_json_str(out, r->uv_bundle);
	w2_buf_append_str(out, ",\"uvConfig\":");
	w2_buf_append_json_str(out, r->uv_config);
	w2_buf_append_str(out, ",\"uvHandler\":");
	w2_buf_append_json_str(out, r->uv_handler);
	w2_buf_append_str(out, ",\"uvClient\":");
	w2_buf_append_json_str(out, r->uv_client);
	w2_buf_append_str(out, ",\"uvSw\":");
	w2_buf_append_json_str(out, r->uv_sw);
	w2_buf_append_str(out, ",\"sj\":");
	w2_buf_append_json_str(out, r->sj_js);
	w2_buf_append_str(out, ",\"sjWasm\":");
	w2_buf_append_json_str(out, r->sj_wasm);
	w2_buf_append_str(out, ",\"sjControllerApi\":");
	w2_buf_append_json_str(out, r->sj_ctrl_api);
	w2_buf_append_str(out, ",\"sjControllerInject\":");
	w2_buf_append_json_str(out, r->sj_ctrl_inject);
	w2_buf_append_str(out, ",\"sjControllerSw\":");
	w2_buf_append_json_str(out, r->sj_ctrl_sw);

	w2_buf_append_str(out, "},\"uvConfig\":{\"prefix\":");
	w2_buf_append_json_str(out, r->uv_service);
	w2_buf_append_str(out, ",\"handler\":");
	w2_buf_append_json_str(out, r->uv_handler);
	w2_buf_append_str(out, ",\"bundle\":");
	w2_buf_append_json_str(out, r->uv_bundle);
	w2_buf_append_str(out, ",\"config\":");
	w2_buf_append_json_str(out, r->uv_config);
	w2_buf_append_str(out, ",\"client\":");
	w2_buf_append_json_str(out, r->uv_client);
	w2_buf_append_str(out, ",\"sw\":");
	w2_buf_append_json_str(out, r->uv_sw);

	w2_buf_append_str(out, "},\"sjConfig\":{\"prefix\":");
	w2_buf_append_json_str(out, r->scram_service);
	w2_buf_append_str(out, ",");
	w2_buf_append_json_str(out, r->sj_path_key);
	w2_buf_append_str(out, ":");
	w2_buf_append_json_str(out, r->sj_js);
	w2_buf_append_str(out, ",\"wasmPath\":");
	w2_buf_append_json_str(out, r->sj_wasm);
	w2_buf_append_str(out, ",\"injectPath\":");
	w2_buf_append_json_str(out, r->sj_ctrl_inject);

	w2_buf_append_str(out, "},\"hu\":{\"queryPath\":");
	w2_buf_append_json_str(out, r->query_path);
	w2_buf_append_str(out, ",\"gamePath\":");
	w2_buf_append_json_str(out, r->game_path);
	w2_buf_append_str(out, ",\"playPath\":");
	w2_buf_append_json_str(out, r->play_path);
	w2_buf_append_str(out, ",\"playerPath\":");
	w2_buf_append_json_str(out, r->player_path);
	w2_buf_append_str(out, ",\"launchBase\":");
	w2_buf_append_json_str(out, r->launch_base);
	w2_buf_append_str(out, ",\"webretroPath\":");
	w2_buf_append_json_str(out, r->webretro_path);
	w2_buf_append_str(out, ",\"assetPrefix\":");
	w2_buf_append_json_str(out, r->asset_prefix);
	w2_buf_append_str(out, ",\"imagePrefix\":");
	w2_buf_append_json_str(out, r->image_prefix);
	w2_buf_append_str(out, "}}");
}

bool w2_is_main_website(const w2_ctx *ctx, const hw_app_http_req *req) {
	if (!ctx->cfg.main_website[0]) return true;
	const char *host = (req && req->host) ? req->host : w2_req_header(req, "Host");
	if (!host || !*host) return false;
	char bare_host[256];
	snprintf(bare_host, sizeof(bare_host), "%s", host);
	char *colon = strchr(bare_host, ':');
	if (colon) *colon = '\0';
	return strcasecmp(bare_host, ctx->cfg.main_website) == 0;
}

bool w2_is_https_req(const hw_app_http_req *req) {
	const char *xfp = w2_req_header(req, "X-Forwarded-Proto");
	if (xfp && strncasecmp(xfp, "http", 4) == 0) {
		return strncasecmp(xfp, "https", 5) == 0;
	}
	const char *host = (req && req->host) ? req->host : w2_req_header(req, "Host");
	if (!host) return true;
	return strncmp(host, "localhost", 9) != 0 && strncmp(host, "127.0.0.1", 9) != 0;
}
