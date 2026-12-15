/*
 * hw_module.c - holyWisp App Integration ABI (HW_APP_ABI_VERSION 1) entrypoint for website2.
 *
 * Exports `const hw_app_module *hw_app_module_v1(void)` for dynamic loading as libhw_website2.so
 * via `use website2;` in holyWisp.
 */
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void *mod_init(const hw_app_host_ctx *host, char *err, size_t err_cap) {
	if (!host || host->abi_version != HW_APP_ABI_VERSION) {
		if (err && err_cap) snprintf(err, err_cap, "website2: unsupported hw_app ABI version");
		return NULL;
	}
	w2_ctx *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) {
		if (err && err_cap) snprintf(err, err_cap, "website2: out of memory");
		return NULL;
	}
	pthread_rwlock_init(&ctx->lock, NULL);
	pthread_mutex_init(&ctx->ws_mu, NULL);
	for (size_t i = 0; i < W2_MAX_WS_SLOTS; i++) {
		ctx->ws_slots[i].upstream_fd = -1;
	}

	/* Prefer dedicated WEBSITE2_PG_DSN so website2 can target the `holy` DB independently of
	 * holyWisp's global HOLYWISP_PG_DSN (e.g. fg_api_beta); otherwise borrow host->pg. */
	ctx->redis = host->redis;
	const char *w2_dsn = getenv("WEBSITE2_PG_DSN");
	if (!w2_dsn || !w2_dsn[0]) w2_dsn = getenv("WEBSITE2_DATABASE_URL");
	if (w2_dsn && w2_dsn[0]) {
		ctx->owned_pg = w2_pg_pool_new(w2_dsn, 8);
		if (!ctx->owned_pg) {
			if (err && err_cap) snprintf(err, err_cap, "website2: failed to initialize WEBSITE2_PG_DSN pool");
			pthread_mutex_destroy(&ctx->ws_mu);
			pthread_rwlock_destroy(&ctx->lock);
			free(ctx);
			return NULL;
		}
		ctx->pg = ctx->owned_pg;
	} else {
		ctx->pg = host->pg;
	}
	ctx->now_ms = host->now_ms;
	ctx->wall_sec = host->wall_sec;
	ctx->clock_ud = host->clock_ud;
	ctx->started_sec = ctx->wall_sec ? ctx->wall_sec(ctx->clock_ud) : (int64_t)time(NULL);

	w2_config_load(&ctx->cfg, host->arg);
	(void)w2_load_proxy_build(ctx);
	w2_discover_astro_assets(ctx);
	(void)w2_load_templates(ctx);
	return ctx;
}

static int mod_on_http(void *state, const hw_app_http_req *req, hw_app_http_resp *resp) {
	w2_ctx *ctx = (w2_ctx *)state;
	if (!ctx || !req || !resp || !req->path) return -1;

	if (!w2_path_is_safe(req->path)) {
		return w2_resp_error(resp, 400, "Invalid request path"), 1;
	}

	char norm[W2_MAX_PATH];
	if (w2_normalize_path(req->path, norm, sizeof(norm)) != 0) {
		return w2_resp_error(resp, 400, "Invalid request path"), 1;
	}

	atomic_fetch_add(&ctx->requests, 1);

	char seed[128];
	bool minted_seed = false;
	w2_resolve_request_seed(ctx, req, seed, sizeof(seed), &minted_seed);

	w2_route_map routes;
	w2_route_map_build(ctx, seed, &routes);

	int rc = w2_route_theatre(ctx, req, norm, &routes, resp);
	if (rc == 0) rc = w2_route_site(ctx, req, norm, &routes, minted_seed, resp);
	if (rc == 0) rc = w2_route_cdn(ctx, req, norm, &routes, minted_seed, resp);
	return rc;
}

static int mod_on_ws(void *state, hw_app_ws_conn *conn, const hw_app_ws_frame *frame) {
	w2_ctx *ctx = (w2_ctx *)state;
	if (!ctx || !conn || !frame) return -1;
	return w2_ws_handle(ctx, conn, frame);
}

static int mod_on_reload(void *state, char *err, size_t err_cap) {
	w2_ctx *ctx = (w2_ctx *)state;
	(void)err;
	(void)err_cap;
	if (!ctx) return -1;
	atomic_fetch_add(&ctx->reload_gen, 1);
	(void)w2_load_proxy_build(ctx);
	w2_discover_astro_assets(ctx);
	(void)w2_load_templates(ctx);
	return 0;
}

static void mod_destroy(void *state) {
	w2_ctx *ctx = (w2_ctx *)state;
	if (!ctx) return;
	pthread_mutex_lock(&ctx->ws_mu);
	for (size_t i = 0; i < W2_MAX_WS_SLOTS; i++) {
		if (ctx->ws_slots[i].active && ctx->ws_slots[i].upstream_fd >= 0) {
			close(ctx->ws_slots[i].upstream_fd);
		}
	}
	pthread_mutex_unlock(&ctx->ws_mu);
	w2_free_templates(ctx);
	pthread_mutex_destroy(&ctx->ws_mu);
	pthread_rwlock_destroy(&ctx->lock);
	if (ctx->owned_pg) {
		w2_pg_pool_free(ctx->owned_pg);
		ctx->owned_pg = NULL;
	}
	/* Never destroy borrowed host->redis or host->pg. */
	free(ctx);
}

static const hw_app_module K_WEBSITE2_MODULE = {
    .abi_version = HW_APP_ABI_VERSION,
    .name = "website2",
    .default_mounts =
        {
            "/v1/",
            "/v2/",
            "/api/",
            "/cdn/",
            "/theatre/",
            "/_astro/",
            "/hub",
            "/settings",
            "/admin",
            "/pro",
            "/register",
            "/uv",
            "/sj",
            "/flash",
            "/robots.txt",
            "/manifest.json",
        },
    .default_mount_count = 16,
    .init = mod_init,
    .on_http = mod_on_http,
    .on_ws = mod_on_ws,
    .allow_domain = NULL,
    .on_reload = mod_on_reload,
    .destroy = mod_destroy,
};

HW_W2_EXPORT const hw_app_module *hw_app_module_v1(void) {
	return &K_WEBSITE2_MODULE;
}
