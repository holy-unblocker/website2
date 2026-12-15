/*
 * state.h - Internal state, config, crypto, proxy-route, PG, and route handler declarations.
 */
#ifndef HW_WEBSITE2_STATE_H
#define HW_WEBSITE2_STATE_H

#include "hw_website2.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define W2_MAX_PATH        4096
#define W2_MAX_BUILD_FILES 64
#define W2_MAX_TEMPLATES   32
#define W2_MAX_WS_SLOTS    128

typedef struct w2_buf {
	char *data;
	size_t len;
	size_t cap;
	bool oom;
} w2_buf;

typedef struct w2_build_file {
	char public_path[128];
	char hashed_path[128];
} w2_build_file;

typedef struct w2_proxy_build {
	bool loaded;
	char seed[128];
	char service_worker[W2_MAX_PATH];
	char bootstrap[W2_MAX_PATH];
	w2_build_file files[W2_MAX_BUILD_FILES];
	size_t file_count;
} w2_proxy_build;

typedef struct w2_route_map {
	char seed[128];
	char service_worker[128];
	char uv_service[128];
	char scram_service[128];
	char register_uv[32];
	char register_sj[32];

	char query_path[128];
	char game_path[128];
	char play_path[128];
	char player_path[128];
	char launch_base[32];
	char webretro_path[128];
	char asset_prefix[128];
	char image_prefix[128];

	/* Vendor asset paths (either from proxy-build.json or derived from seed). */
	char baremux_index[128];
	char baremux_worker[128];
	char baremod_index[128];
	char epoxy_index[128];
	char libcurl_index[128];
	char uv_bundle[128];
	char uv_config[128];
	char uv_handler[128];
	char uv_client[128];
	char uv_sw[128];
	char sj_js[128];
	char sj_wasm[128];
	char sj_ctrl_api[128];
	char sj_ctrl_inject[128];
	char sj_ctrl_sw[128];
	char sj_path_key[64];
} w2_route_map;

typedef struct w2_config {
	char dist_dir[W2_MAX_PATH];
	char templates_dir[W2_MAX_PATH];
	char server_dir[2048];
	char proxy_build_file[2560];
	char theatre_dir[2048];
	char public_dir[W2_MAX_PATH];
	char fg_dir[W2_MAX_PATH];
	char fg_upstream[512];
	char fg_upstream_host[256];
	char main_website[256];
	char wisp_url[512];
	char bare_url[512];
	char adsense_client[128];
	char hat_badge[32];
	bool admin_signup_enabled;
	bool play_counting_enabled;
	bool accounts_enabled;
	bool tor_available;
	bool upstream_fetch_enabled;
	bool fg_upstream_explicit;
	bool host_cors;
} w2_config;

typedef struct w2_ws_slot {
	bool active;
	uint64_t conn_id;
	int upstream_fd;
	char path[256];
} w2_ws_slot;

typedef struct w2_template_entry {
	char name[64];
	char *html;
	size_t len;
} w2_template_entry;

typedef struct w2_ctx {
	hw_app_redis *redis;      /* Borrowed from holyWisp: never destroy */
	hw_app_pg_pool *pg;       /* Active pool: owned_pg if WEBSITE2_PG_DSN is set, else host->pg */
	hw_app_pg_pool *owned_pg; /* Owned pool from WEBSITE2_PG_DSN / WEBSITE2_DATABASE_URL */
	uint64_t (*now_ms)(void *clock_ud);
	int64_t (*wall_sec)(void *clock_ud);
	void *clock_ud;

	w2_config cfg;
	w2_proxy_build build;
	pthread_rwlock_t lock;

	int64_t started_sec;
	_Atomic uint64_t requests;
	_Atomic uint64_t ws_connections;
	_Atomic uint64_t reload_gen;

	/* Discovered _astro layout CSS/JS files for fallback SSR HTML pages */
	char astro_css[16][128];
	size_t astro_css_count;

	/* Cached rendered Astro HTML templates from WEBSITE2_TEMPLATES_DIR */
	w2_template_entry templates[W2_MAX_TEMPLATES];
	size_t template_count;

	w2_ws_slot ws_slots[W2_MAX_WS_SLOTS];
	pthread_mutex_t ws_mu;
} w2_ctx;

typedef struct w2_user {
	int64_t id;
	char email[256];
	bool admin;
	bool banned;
	char session_secret[128];
} w2_user;

/* Buffer helpers */
void w2_buf_init(w2_buf *b);
void w2_buf_free(w2_buf *b);
void w2_buf_append(w2_buf *b, const void *data, size_t len);
void w2_buf_append_str(w2_buf *b, const char *s);
void w2_buf_append_char(w2_buf *b, char c);
void w2_buf_appendf(w2_buf *b, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
void w2_buf_append_json_str(w2_buf *b, const char *s);
void w2_buf_append_html_esc(w2_buf *b, const char *s);

/* String, HTTP, Cookie, Query helpers */
const char *w2_req_header(const hw_app_http_req *req, const char *name);
int w2_resp_add_header(hw_app_http_resp *resp, const char *line);
int w2_resp_set_bytes(hw_app_http_resp *resp, int status, const char *ctype, const void *data, size_t len);
int w2_resp_set_buf(hw_app_http_resp *resp, int status, const char *ctype, w2_buf *b);
int w2_resp_json(hw_app_http_resp *resp, int status, const char *json);
int w2_resp_json_buf(hw_app_http_resp *resp, int status, w2_buf *b);
int w2_resp_error(hw_app_http_resp *resp, int status, const char *message);
int w2_resp_redirect(hw_app_http_resp *resp, int status, const char *location);
void w2_resp_apply_cors(const w2_ctx *ctx, hw_app_http_resp *resp);
void w2_resp_apply_iso(hw_app_http_resp *resp, const char *path);

int w2_normalize_path(const char *path, char *out, size_t cap);
bool w2_path_is_safe(const char *path);
int w2_url_decode(const char *in, size_t in_len, char *out, size_t cap);
void w2_url_encode(const char *in, w2_buf *out);
bool w2_query_get(const char *query, const char *key, char *out, size_t cap);
bool w2_cookie_get(const hw_app_http_req *req, const char *name, char *out, size_t cap);
bool w2_form_get(const uint8_t *body, size_t body_len, const char *ctype, const char *key, char *out, size_t cap);

/* JSON helpers (minimal strict parser for flat & nested keys/arrays) */
bool w2_json_validate(const uint8_t *data, size_t len);
int w2_json_get_str(const uint8_t *data, size_t len, const char *key, char *out, size_t cap);
int w2_json_get_int64(const uint8_t *data, size_t len, const char *key, int64_t *out);
int w2_json_get_bool(const uint8_t *data, size_t len, const char *key, bool *out);
int w2_json_get_raw(const uint8_t *data, size_t len, const char *key, char *out, size_t cap);

/* Crypto helpers */
int w2_random_bytes(uint8_t *out, size_t len);
int w2_random_hex(size_t nbytes, char *out, size_t cap);
int w2_sha256(const void *data, size_t len, uint8_t out[32]);
int w2_hmac_sha256(const char *key, const void *data, size_t len, uint8_t out[32]);
int w2_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap);
int w2_base64_decode(const char *in, size_t len, uint8_t *out, size_t cap, size_t *out_len);
int w2_base64url_encode(const uint8_t *in, size_t len, char *out, size_t cap);
int w2_base64url_decode(const char *in, size_t len, uint8_t *out, size_t cap, size_t *out_len);
bool w2_ct_equal(const void *a, size_t alen, const void *b, size_t blen);
int w2_cloak_encrypt(const char *plaintext, size_t plen, char *eckey_b64_out, size_t key_cap,
                     char *cipher_b64_out, size_t cipher_cap);
int w2_scrypt_hash(const char *password, char *out, size_t cap);
bool w2_scrypt_verify(const char *password, const char *stored_hash);

/* Postgres helpers */
hw_app_pg_pool *w2_pg_pool_new(const char *dsn, size_t max_conns);
void w2_pg_pool_free(hw_app_pg_pool *p);
int w2_pg_exec(const w2_ctx *ctx, const char *sql, int nparams, const char *const *params, hw_app_pg_result *out);
void w2_pg_free(hw_app_pg_result *res);
const char *w2_pg_val(const hw_app_pg_result *res, size_t row, size_t col);

/* Config / proxy_routes */
void w2_config_load(w2_config *cfg, const char *arg);
int w2_load_proxy_build(w2_ctx *ctx);
void w2_discover_astro_assets(w2_ctx *ctx);
int w2_load_templates(w2_ctx *ctx);
void w2_free_templates(w2_ctx *ctx);
char *w2_dup_template(const w2_ctx *ctx, const char *name, size_t *len_out);
void w2_route_map_build(const w2_ctx *ctx, const char *seed, w2_route_map *out);
int w2_create_hu_image_path(const w2_route_map *r, const char *id, char *out, size_t cap);
int w2_create_hu_launch_path(const w2_route_map *r, const char *id, char *out, size_t cap);
int w2_create_hu_asset_path(const w2_route_map *r, const char *src, char *out, size_t cap);
bool w2_read_hu_launch_id(const w2_route_map *r, const char *token, char *out, size_t cap);
bool w2_read_hu_asset_value(const w2_route_map *r, const char *pathname, char *out, size_t cap);
bool w2_read_hu_image_id(const w2_route_map *r, const char *pathname, char *out, size_t cap);
void w2_resolve_request_seed(const w2_ctx *ctx, const hw_app_http_req *req, char *seed_out, size_t cap,
                             bool *minted_out);
const char *w2_lookup_build_file(const w2_proxy_build *b, const char *hashed_path);
void w2_serialize_proxy_routes(const w2_route_map *r, w2_buf *out);
bool w2_is_main_website(const w2_ctx *ctx, const hw_app_http_req *req);
bool w2_is_https_req(const hw_app_http_req *req);

/* Auth helpers */
bool w2_resolve_user(const w2_ctx *ctx, const hw_app_http_req *req, w2_user *out);
bool w2_require_theatre_admin(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp, w2_user *out);
int w2_count_admins(const w2_ctx *ctx);
bool w2_can_bootstrap_admin(const w2_ctx *ctx);

/* Route group dispatchers (return 1 handled, 0 not matched, -1 internal error) */
int w2_route_theatre(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                     const w2_route_map *routes, hw_app_http_resp *resp);
int w2_route_cdn(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                 const w2_route_map *routes, bool minted_seed, hw_app_http_resp *resp);
int w2_route_site(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                  const w2_route_map *routes, bool minted_seed, hw_app_http_resp *resp);

int w2_ws_handle(w2_ctx *ctx, hw_app_ws_conn *conn, const hw_app_ws_frame *frame);

/* Shared theatre query helpers for routes_site.c SSR injection */
int w2_theatre_count_public(const w2_ctx *ctx, int64_t *total_out);
int w2_theatre_query_public(const w2_ctx *ctx, const char *q, const char *category, const char *sort,
                            const char *order, int limit, int offset, hw_app_pg_result *res_out);
int w2_theatre_fetch_game(const w2_ctx *ctx, const char *id, const w2_route_map *routes, w2_buf *json_out,
                          char *name_out, size_t name_cap, char *controls_out, size_t controls_cap);

/* Shared static file server helper */
int w2_serve_static_file(const char *root_dir, const char *rel_path, const hw_app_http_req *req,
                         hw_app_http_resp *resp, bool try_precompressed, const char *cache_control,
                         bool apply_coop_coep);
const char *w2_mime_for_path(const char *path, const char **content_encoding_out);

#endif /* HW_WEBSITE2_STATE_H */
