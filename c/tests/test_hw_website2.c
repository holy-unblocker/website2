/*
 * test_hw_website2.c - Full test suite for libhw_website2.so loaded through holyWisp's
 *                      real hw_app_registry (hw_app_registry_load_so + dispatch_http/ws).
 */
#define _POSIX_C_SOURCE 200809L

#include "hw_website2.h"
#include "state.h"

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg)                                                                        \
	do {                                                                                    \
		g_tests_run++;                                                                  \
		if (!(cond)) {                                                                  \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));       \
			g_tests_failed++;                                                       \
		}                                                                               \
	} while (0)

#define CHECK_EQ(a, b, msg)                                                                     \
	do {                                                                                    \
		long long _va = (long long)(a);                                                 \
		long long _vb = (long long)(b);                                                 \
		g_tests_run++;                                                                  \
		if (_va != _vb) {                                                               \
			fprintf(stderr, "FAIL [%s:%d]: %s (got %lld, want %lld)\n", __FILE__,   \
			        __LINE__, (msg), _va, _vb);                                     \
			g_tests_failed++;                                                       \
		}                                                                               \
	} while (0)

/* ---- Mock Postgres pool ---------------------------------------------------------------------- */

typedef struct mock_pg_state {
	int play_count;
	bool admin_exists;
	char last_sql[2048];
	char admin_hash[200];
} mock_pg_state;

static char *dup_str(const char *s) {
	if (!s) return NULL;
	size_t n = strlen(s);
	char *p = malloc(n + 1);
	if (p) memcpy(p, s, n + 1);
	return p;
}

static void add_row(hw_app_pg_result *out, size_t ncols, const char *const *vals) {
	hw_app_pg_row *nr = realloc(out->rows, (out->row_count + 1) * sizeof(*nr));
	assert(nr != NULL);
	out->rows = nr;
	hw_app_pg_row *row = &out->rows[out->row_count++];
	row->col_count = ncols;
	row->cols = calloc(ncols, sizeof(char *));
	assert(row->cols != NULL);
	for (size_t i = 0; i < ncols; i++) {
		row->cols[i] = vals[i] ? dup_str(vals[i]) : NULL;
	}
	out->col_count = ncols;
}

static int mock_pg_exec(void *impl, const char *sql, int nparams, const char *const *params, hw_app_pg_result *out) {
	mock_pg_state *st = (mock_pg_state *)impl;
	memset(out, 0, sizeof(*out));
	snprintf(st->last_sql, sizeof(st->last_sql), "%s", sql ? sql : "");

	if (strstr(sql, "SELECT COUNT(*) FROM users WHERE admin = true")) {
		const char *r[1] = {st->admin_exists ? "1" : "0"};
		add_row(out, 1, r);
		return 0;
	}
	if (strstr(sql, "FROM session s JOIN users u")) {
		if (nparams >= 1 && params[0] && strcmp(params[0], "adm_secret") == 0) {
			const char *r[4] = {"1", "admin@holyunb.locker", "t", "f"};
			add_row(out, 4, r);
		} else if (nparams >= 1 && params[0] && strcmp(params[0], "user_secret") == 0) {
			const char *r[4] = {"2", "user@holyunb.locker", "f", "f"};
			add_row(out, 4, r);
		}
		return 0;
	}
	if (strstr(sql, "FROM users WHERE email = $1")) {
		if (nparams >= 1 && params[0] && strcmp(params[0], "admin@holyunb.locker") == 0) {
			const char *r[4] = {"1", st->admin_hash, "t", "f"};
			add_row(out, 4, r);
		}
		return 0;
	}
	if (strstr(sql, "INSERT INTO session")) {
		return 0;
	}
	if (strstr(sql, "DELETE FROM session")) {
		return 0;
	}
	if (strstr(sql, "UPDATE theatre SET plays = plays + 1")) {
		if (nparams >= 1 && params[0] && strcmp(params[0], "gba1") == 0) {
			st->play_count++;
			const char *r[1] = {"gba1"};
			add_row(out, 1, r);
		}
		return 0;
	}
	if (strstr(sql, "SELECT COUNT(*) FROM theatre WHERE NOT hidden")) {
		const char *r[1] = {"1"};
		add_row(out, 1, r);
		return 0;
	}
	if (strstr(sql, "FROM theatre WHERE id = $1")) {
		if (nparams >= 1 && params[0] && strcmp(params[0], "gba1") == 0) {
			const char *r[8] = {"gba1", "Advance Game", "action,rpg", "emulator.gba",
			                    "./gba/test.gba", "[{\"keys\":[\"wasd\"],\"label\":\"Move\"}]", "42", "f"};
			add_row(out, 8, r);
		}
		return 0;
	}
	if (strstr(sql, "FROM theatre a")) {
		if (strstr(sql, "string_to_array") && nparams >= 1) {
			/* When groupBy loops categories, only return row for "action" so groups isn't duplicated 9x. */
			bool has_action = false;
			for (int i = 0; i < nparams; i++) {
				if (params[i] && strcmp(params[i], "action") == 0) has_action = true;
			}
			if (!has_action && strstr(sql, "LIMIT")) return 0;
		}
		const char *r[9] = {"gba1", "Advance Game", "action,rpg", "emulator.gba",
		                    "./gba/test.gba", "[{\"keys\":[\"wasd\"],\"label\":\"Move\"}]", "42", "f", "1"};
		add_row(out, 9, r);
		return 0;
	}
	if (strstr(sql, "INSERT INTO theatre")) {
		const char *r[8] = {"new1", "New Game", "action", "embed", "https://example.com/", "[]", "0", "f"};
		add_row(out, 8, r);
		return 0;
	}
	if (strstr(sql, "UPDATE theatre SET name=")) {
		const char *r[8] = {"gba1", "Updated Game", "action", "embed", "https://example.com/", "[]", "5", "f"};
		add_row(out, 8, r);
		return 0;
	}
	if (strstr(sql, "DELETE FROM theatre WHERE id = $1")) {
		if (nparams >= 1 && params[0] && strcmp(params[0], "gba1") == 0) {
			const char *r[1] = {"gba1"};
			add_row(out, 1, r);
		}
		return 0;
	}
	if (strstr(sql, "FROM theatre ORDER BY")) {
		const char *r[8] = {"gba1", "Advance Game", "action,rpg", "emulator.gba",
		                    "./gba/test.gba", "[]", "42", "f"};
		add_row(out, 8, r);
		return 0;
	}
	return 0;
}

static const hw_app_pg_ops K_MOCK_PG_OPS = {
    .exec_params = mock_pg_exec,
    .stats = NULL,
    .destroy = NULL,
};

/* ---- Mock WebSocket transport ---------------------------------------------------------------- */

typedef struct mock_ws_cap {
	enum hw_app_ws_opcode last_op;
	char last_data[512];
	size_t last_len;
	int send_count;
	bool closed;
} mock_ws_cap;

static int mock_ws_send(hw_app_ws_conn *conn, enum hw_app_ws_opcode op, const uint8_t *data, size_t len) {
	mock_ws_cap *cap = (mock_ws_cap *)conn->transport_ud;
	cap->last_op = op;
	cap->last_len = len < sizeof(cap->last_data) ? len : sizeof(cap->last_data) - 1;
	if (data && cap->last_len > 0) memcpy(cap->last_data, data, cap->last_len);
	cap->last_data[cap->last_len] = '\0';
	cap->send_count++;
	return 0;
}

static void mock_ws_close(hw_app_ws_conn *conn, uint16_t code, const char *reason) {
	(void)code;
	(void)reason;
	mock_ws_cap *cap = (mock_ws_cap *)conn->transport_ud;
	cap->closed = true;
}

static uint64_t mock_now_ms(void *ud) {
	(void)ud;
	return 1765800000000ULL;
}

static int64_t mock_wall_sec(void *ud) {
	(void)ud;
	return 1765800000LL;
}

static bool has_resp_header(const hw_app_http_resp *resp, const char *needle) {
	for (size_t i = 0; i < resp->extra_header_count; i++) {
		if (strstr(resp->extra_headers[i], needle) != NULL) return true;
	}
	return false;
}

static void write_tmp_file(const char *path, const void *data, size_t len) {
	FILE *fp = fopen(path, "wb");
	assert(fp != NULL);
	if (len > 0) {
		size_t w = fwrite(data, 1, len, fp);
		assert(w == len);
	}
	fclose(fp);
}

static void rm_tree(const char *path) {
	DIR *d = opendir(path);
	if (!d) {
		unlink(path);
		return;
	}
	struct dirent *ent;
	char sub[1024];
	while ((ent = readdir(d)) != NULL) {
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
		snprintf(sub, sizeof(sub), "%s/%s", path, ent->d_name);
		struct stat st;
		if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
			rm_tree(sub);
		} else {
			unlink(sub);
		}
	}
	closedir(d);
	rmdir(path);
}

/* ---- Unit tests for crypto, scrypt, cloak, and proxy routes ---------------------------------- */

static void test_crypto_and_cloak(void) {
	char pw_hash[200];
	CHECK_EQ(w2_scrypt_hash("hunter2_secret", pw_hash, sizeof(pw_hash)), 0, "scrypt hash");
	CHECK(w2_scrypt_verify("hunter2_secret", pw_hash), "scrypt verify positive");
	CHECK(!w2_scrypt_verify("wrong_password", pw_hash), "scrypt verify negative");

	/* Exact Node.js crypto.scrypt("correct horse battery staple", "0123456789abcdef", 64) vector */
	const char *node_hash =
	    "0123456789abcdef:"
	    "b632b4ded46f123a8270fc2682d75d324823957ae4f14fdbf6b22f7de04c282"
	    "73195c915a2006d4cac239370a909c490857d17d8206487bc7cfa158dd0468049";
	CHECK(w2_scrypt_verify("correct horse battery staple", node_hash), "Node.js scrypt vector matches");
	CHECK(!w2_scrypt_verify("wrong", node_hash), "Node.js scrypt vector rejects wrong pw");

	const char *plain = "{\"transport\":\"epoxy\",\"engine\":\"uv\"}";
	char eckey[128], cipher[512];
	CHECK_EQ(w2_cloak_encrypt(plain, strlen(plain), eckey, sizeof(eckey), cipher, sizeof(cipher)), 0,
	         "cloak encrypt");

	uint8_t comb[48], ct[512], dec[512];
	size_t comb_len = 0, ct_len = 0;
	CHECK_EQ(w2_base64_decode(eckey, strlen(eckey), comb, sizeof(comb), &comb_len), 0, "decode eckey");
	CHECK_EQ(comb_len, 48, "eckey 48 bytes");
	CHECK_EQ(w2_base64_decode(cipher, strlen(cipher), ct, sizeof(ct), &ct_len), 0, "decode cipher");

	EVP_CIPHER_CTX *ec = EVP_CIPHER_CTX_new();
	int l1 = 0, l2 = 0;
	CHECK(EVP_DecryptInit_ex(ec, EVP_aes_256_cbc(), NULL, comb + 16, comb) == 1, "decrypt init");
	CHECK(EVP_DecryptUpdate(ec, dec, &l1, ct, (int)ct_len) == 1, "decrypt update");
	CHECK(EVP_DecryptFinal_ex(ec, dec + l1, &l2) == 1, "decrypt final");
	EVP_CIPHER_CTX_free(ec);
	dec[l1 + l2] = '\0';
	CHECK(strcmp((const char *)dec, plain) == 0, "cloak AES-256-CBC roundtrip");
}

/* ---- Integration tests via holyWisp hw_app_registry ------------------------------------------ */

static void test_registry_and_routes(void) {
	char tmp_root[] = "/tmp/w2_test_XXXXXX";
	CHECK(mkdtemp(tmp_root) != NULL, "mkdtemp");

	char theatre_dir[256], thumbs_dir[320], html5_dir[320], webretro_dir[384], fg_dir[256];
	snprintf(theatre_dir, sizeof(theatre_dir), "%s/theatre", tmp_root);
	snprintf(thumbs_dir, sizeof(thumbs_dir), "%s/thumbnails", theatre_dir);
	snprintf(html5_dir, sizeof(html5_dir), "%s/html5", theatre_dir);
	snprintf(webretro_dir, sizeof(webretro_dir), "%s/webretro", html5_dir);
	snprintf(fg_dir, sizeof(fg_dir), "%s/fg", tmp_root);
	mkdir(theatre_dir, 0755);
	mkdir(thumbs_dir, 0755);
	mkdir(html5_dir, 0755);
	mkdir(webretro_dir, 0755);
	mkdir(fg_dir, 0755);

	char fpath[768];
	snprintf(fpath, sizeof(fpath), "%s/hello.txt", theatre_dir);
	write_tmp_file(fpath, "hello theatre world", 19);
	snprintf(fpath, sizeof(fpath), "%s/game.js.br", theatre_dir);
	write_tmp_file(fpath, "BRDATA", 6);
	snprintf(fpath, sizeof(fpath), "%s/Build.wasm.unityweb", theatre_dir);
	write_tmp_file(fpath, "WASM", 4);
	snprintf(fpath, sizeof(fpath), "%s/.hidden", theatre_dir);
	write_tmp_file(fpath, "secret", 6);
	snprintf(fpath, sizeof(fpath), "%s/gba1.webp", thumbs_dir);
	write_tmp_file(fpath, "RIFF\x00\x00\x00\x00WEBPVP8 ", 16);
	snprintf(fpath, sizeof(fpath), "%s/index.html", webretro_dir);
	write_tmp_file(fpath, "<h1>webretro</h1>", 17);
	snprintf(fpath, sizeof(fpath), "%s/index.html", fg_dir);
	write_tmp_file(fpath, "<h1>fg</h1>", 11);

	mock_pg_state pg_st;
	memset(&pg_st, 0, sizeof(pg_st));
	pg_st.admin_exists = true;
	CHECK_EQ(w2_scrypt_hash("adminpass123", pg_st.admin_hash, sizeof(pg_st.admin_hash)), 0, "admin scrypt");

	hw_app_pg_pool pg_pool = {.impl = &pg_st, .ops = &K_MOCK_PG_OPS, .owns_impl = 0};

	char arg[1024];
	snprintf(arg, sizeof(arg),
	         "dist=/home/dev/src/website2/dist/client theatre=%s fg_dir=%s main_website=holyunb.locker",
	         theatre_dir, fg_dir);

	hw_app_host_ctx host = {
	    .abi_version = HW_APP_ABI_VERSION,
	    .redis = NULL,
	    .pg = &pg_pool,
	    .now_ms = mock_now_ms,
	    .wall_sec = mock_wall_sec,
	    .clock_ud = NULL,
	    .arg = arg,
	};

	hw_app_registry *reg = hw_app_registry_new();
	CHECK(reg != NULL, "registry new");
	char err[256] = "";
	int lrc = hw_app_registry_load_so(reg, WEBSITE2_MODULE_DIR, "website2", &host, err, sizeof(err));
	if (lrc != 0) fprintf(stderr, "load_so err: %s\n", err);
	CHECK_EQ(lrc, 0, "hw_app_registry_load_so libhw_website2.so");

	/* Ensure /wisp/ is NOT hijacked by on_ws, while /cdn/html5/fg/socket IS. */
	CHECK_EQ(hw_app_registry_has_ws_mount(reg, "/wisp/"), 0, "wisp WS not hijacked");
	CHECK_EQ(hw_app_registry_has_ws_mount(reg, "/wisp/1fb2cc913a"), 0, "keyed wisp WS not hijacked");
	CHECK_EQ(hw_app_registry_has_ws_mount(reg, "/cdn/html5/fg/socket"), 1, "fg socket WS mounted");

	hw_app_http_resp resp;

	/* 1. /api/status & /healthz & /api/config */
	hw_app_http_resp_init(&resp);
	hw_app_http_req req = {.method = "GET", .path = "/api/status", .host = "holyunb.locker", .client_ip = "1.2.3.4"};
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /api/status");
	CHECK_EQ(resp.status, 200, "status 200");
	CHECK(strstr((const char *)resp.body, "\"app\":\"website2\"") != NULL, "status json body");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/api/config";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /api/config");
	CHECK_EQ(resp.status, 200, "config 200");
	CHECK(strstr((const char *)resp.body, "wss://holyunb.locker/wisp/") != NULL, "config wisp");
	hw_app_http_resp_free(&resp);

	// 2. /v1/games/*
	hw_app_http_resp_init(&resp);
	req.path = "/v1/games/";
	req.query = "limit=10&sort=popular";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /v1/games/");
	CHECK_EQ(resp.status, 200, "v1/games 200");
	CHECK(has_resp_header(&resp, "Access-Control-Allow-Origin: *"), "v1/games CORS");
	CHECK(strstr((const char *)resp.body, "\"Advance Game\"") != NULL, "v1/games row");
	CHECK(strstr((const char *)resp.body, "\"imagePath\":\"/cdn/") != NULL, "v1/games imagePath");
	CHECK(strstr((const char *)resp.body, "\"launchPath\":\"/hub/?v=") != NULL, "v1/games launchPath");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.query = "groupBy=category&limitPerGroup=5";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /v1/games/ groupBy");
	CHECK_EQ(resp.status, 200, "v1/games groupBy 200");
	CHECK(strstr((const char *)resp.body, "\"groups\":[{\"key\":\"action\"") != NULL, "groups payload");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.query = "unknownKey=1";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /v1/games/ bad query");
	CHECK_EQ(resp.status, 400, "bad query 400");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/v1/games/gba1";
	req.query = NULL;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /v1/games/gba1");
	CHECK_EQ(resp.status, 200, "v1/games/gba1 200");
	CHECK(strstr((const char *)resp.body, "\"assetPath\":\"/cdn/") != NULL, "gba1 assetPath");
	CHECK(strstr((const char *)resp.body, "\"playerPath\":\"/cdn/") != NULL, "gba1 playerPath");
	hw_app_http_resp_free(&resp);

	/* 3. /v2/query, /v2/game, /v2/play */
	hw_app_http_resp_init(&resp);
	req.method = "POST";
	req.path = "/v2/play";
	const uint8_t play_body[] = "{\"id\":\"gba1\"}";
	req.body = play_body;
	req.body_len = sizeof(play_body) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "POST /v2/play");
	CHECK_EQ(resp.status, 200, "v2/play 200");
	CHECK_EQ(pg_st.play_count, 1, "play count incremented");
	hw_app_http_resp_free(&resp);

	/* 4. /cdn/index.js & derived service worker & register rewrite */
	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.path = "/cdn/index.js";
	req.body = NULL;
	req.body_len = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/index.js");
	CHECK_EQ(resp.status, 200, "cdn/index.js 200");
	CHECK(resp.body_len > 1000, "served real hu-bootstrap.js");
	hw_app_http_resp_free(&resp);

	/* Seed from /home/dev/src/website2/dist/server/proxy-build.json */
	w2_ctx fake_ctx;
	memset(&fake_ctx, 0, sizeof(fake_ctx));
	w2_config_load(&fake_ctx.cfg, arg);
	(void)w2_load_proxy_build(&fake_ctx);
	w2_route_map rmap;
	w2_route_map_build(&fake_ctx, fake_ctx.build.seed, &rmap);

	/* Verify byte-for-byte parity with Node.js proxyRoutes.js */
	CHECK(strcmp(rmap.service_worker, "/_astro/jl-ZFL3D.js") == 0, "Node parity sw");
	CHECK(strcmp(rmap.uv_service, "/_astro/6Z6TsF-X.js/") == 0, "Node parity uvService");
	CHECK(strcmp(rmap.scram_service, "/_astro/RX7LWFzz.js/") == 0, "Node parity scramService");
	CHECK(strcmp(rmap.query_path, "/cdn/WUu8ofhH/deX6lQH0") == 0, "Node parity queryPath");
	CHECK(strcmp(rmap.game_path, "/cdn/vn8YUt0f/tDxCScap") == 0, "Node parity gamePath");
	CHECK(strcmp(rmap.play_path, "/cdn/hd0zOZgM/4tchCCe7") == 0, "Node parity playPath");
	CHECK(strcmp(rmap.player_path, "/cdn/11Vib-Qe/nVh9frGf.html") == 0, "Node parity playerPath");
	CHECK(strcmp(rmap.webretro_path, "/cdn/qhshuUhP/5wOgxU3E") == 0, "Node parity webretroPath");
	CHECK(strcmp(rmap.asset_prefix, "/cdn/B4-OQZpp/cJB0kjxN/") == 0, "Node parity assetPrefix");
	CHECK(strcmp(rmap.image_prefix, "/cdn/PsRu_zYJ/RK_Zi7Fu/") == 0, "Node parity imagePrefix");
	CHECK(strcmp(rmap.sj_path_key, "VVYtPKYFdhtN") == 0, "Node parity scramjetPath key");

	hw_app_http_resp_init(&resp);
	req.path = rmap.service_worker;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET derived sw.js");
	CHECK_EQ(resp.status, 200, "sw.js 200");
	CHECK(has_resp_header(&resp, "Service-Worker-Allowed: /"), "sw allowed header");
	hw_app_http_resp_free(&resp);

	char uv_req_path[256];
	snprintf(uv_req_path, sizeof(uv_req_path), "%shttps://example.org", rmap.uv_service);
	hw_app_http_resp_init(&resp);
	req.path = uv_req_path;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET uvService register rewrite");
	CHECK_EQ(resp.status, 200, "uvService 200");
	CHECK(strstr((const char *)resp.body, "data-register-engine=\"uv\"") != NULL, "uv register markup");
	CHECK(strstr((const char *)resp.body, "id=\"eckey\"") != NULL, "eckey present");
	hw_app_http_resp_free(&resp);

	/* Opaque huRouter query, player redirect, image, and webretro */
	hw_app_http_resp_init(&resp);
	req.path = rmap.query_path;
	req.query = "limit=5";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET opaque hu queryPath");
	CHECK_EQ(resp.status, 200, "opaque query 200");
	hw_app_http_resp_free(&resp);

	char launch_path[768], img_path[768];
	CHECK_EQ(w2_create_hu_launch_path(&rmap, "gba1", launch_path, sizeof(launch_path)), 0, "launch path");
	CHECK_EQ(w2_create_hu_image_path(&rmap, "gba1", img_path, sizeof(img_path)), 0, "image path");
	CHECK(strcmp(img_path, "/cdn/PsRu_zYJ/RK_Zi7Fu/Z2JhMQ.EnBwIwFChK20c2ha.webp") == 0, "Node parity imagePath");
	CHECK(strcmp(launch_path, "/hub/?v=Z2JhMQ.LCjjgRInehqJjslJ") == 0, "Node parity launchPath");
	const char *vparam = strstr(launch_path, "v=");
	CHECK(vparam != NULL, "v= in launchPath");

	hw_app_http_resp_init(&resp);
	req.path = rmap.player_path;
	req.query = vparam;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET opaque playerPath");
	CHECK_EQ(resp.status, 302, "player 302 redirect");
	CHECK(has_resp_header(&resp, rmap.webretro_path), "redirects to webretro");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = img_path;
	req.query = NULL;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET opaque imagePath");
	CHECK_EQ(resp.status, 200, "image 200");
	CHECK(strcmp(resp.content_type, "image/webp") == 0, "image/webp MIME");
	hw_app_http_resp_free(&resp);

	/* 5. Theatre CDN static, precompressed .br, UnityWeb, Range 206, traversal block */
	hw_app_http_resp_init(&resp);
	req.path = "/cdn/hello.txt";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/hello.txt");
	CHECK_EQ(resp.status, 200, "hello.txt 200");
	CHECK(has_resp_header(&resp, "Cross-Origin-Opener-Policy: same-origin"), "COOP header");
	CHECK(has_resp_header(&resp, "Cross-Origin-Embedder-Policy: credentialless"), "COEP header");
	hw_app_http_resp_free(&resp);

	hw_app_header rng_hdrs[1] = {{"Range", "bytes=0-4"}};
	hw_app_http_resp_init(&resp);
	req.headers = rng_hdrs;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/hello.txt Range");
	CHECK_EQ(resp.status, 206, "Range 206");
	CHECK_EQ(resp.body_len, 5, "Range 5 bytes");
	CHECK(memcmp(resp.body, "hello", 5) == 0, "Range body match");
	hw_app_http_resp_free(&resp);

	hw_app_header br_hdrs[1] = {{"Accept-Encoding", "gzip, br"}};
	hw_app_http_resp_init(&resp);
	req.path = "/theatre/game.js";
	req.headers = br_hdrs;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /theatre/game.js (.br)");
	CHECK_EQ(resp.status, 200, ".br 200");
	CHECK(has_resp_header(&resp, "Content-Encoding: br"), "Content-Encoding: br");
	CHECK(strstr(resp.content_type, "application/javascript") != NULL, "inner JS mime");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/cdn/Build.wasm.unityweb";
	req.headers = NULL;
	req.header_count = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET unityweb");
	CHECK_EQ(resp.status, 200, "unityweb 200");
	CHECK(strcmp(resp.content_type, "application/wasm") == 0, "unityweb wasm MIME");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/cdn/.hidden";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET hidden dotfile");
	CHECK_EQ(resp.status, 404, "dotfile 404");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/cdn/../fg/index.html";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 0, "registry rejects .. traversal");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/cdn/%2e%2e/fg/index.html";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "encoded traversal handled");
	CHECK_EQ(resp.status, 404, "encoded traversal rejected 404");
	hw_app_http_resp_free(&resp);

	/* HEAD and ETag 304 on /cdn/hello.txt */
	hw_app_http_resp_init(&resp);
	req.method = "HEAD";
	req.path = "/cdn/hello.txt";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "HEAD /cdn/hello.txt");
	CHECK_EQ(resp.status, 200, "HEAD 200");
	CHECK_EQ(resp.body_len, 0, "HEAD empty body");
	const char *etag_val = NULL;
	for (size_t i = 0; i < resp.extra_header_count; i++) {
		if (strncmp(resp.extra_headers[i], "ETag: ", 6) == 0) etag_val = resp.extra_headers[i] + 6;
	}
	CHECK(etag_val != NULL, "ETag header present");
	char etag_copy[96] = "";
	if (etag_val) snprintf(etag_copy, sizeof(etag_copy), "%s", etag_val);
	hw_app_http_resp_free(&resp);

	hw_app_header inm_hdrs[1] = {{"If-None-Match", etag_copy}};
	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.headers = inm_hdrs;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/hello.txt If-None-Match");
	CHECK_EQ(resp.status, 304, "304 Not Modified");
	hw_app_http_resp_free(&resp);
	req.headers = NULL;
	req.header_count = 0;

	// 6. /cdn/html5/fg/* and /cdn/html5/fg/socket WS
	hw_app_http_resp_init(&resp);
	req.path = "/cdn/html5/fg";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/html5/fg");
	CHECK_EQ(resp.status, 301, "fg redirect 301");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/cdn/html5/fg/index.html";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /cdn/html5/fg/index.html");
	CHECK_EQ(resp.status, 200, "fg index 200");
	CHECK(has_resp_header(&resp, "Access-Control-Allow-Origin: *"), "fg CORS");
	hw_app_http_resp_free(&resp);

	mock_ws_cap wscap;
	memset(&wscap, 0, sizeof(wscap));
	hw_app_ws_conn wsconn = {
	    .conn_id = 42,
	    .path = "/cdn/html5/fg/socket",
	    .client_ip = "1.2.3.4",
	    .send = mock_ws_send,
	    .close = mock_ws_close,
	    .transport_ud = &wscap,
	};
	CHECK_EQ(hw_app_registry_dispatch_ws(reg, &wsconn, &(hw_app_ws_frame){HW_APP_WS_OPEN, NULL, 0}), 1, "WS OPEN");
	CHECK_EQ(hw_app_registry_dispatch_ws(reg, &wsconn, &(hw_app_ws_frame){HW_APP_WS_PING, (const uint8_t *)"hi", 2}),
	         1, "WS PING");
	CHECK_EQ(wscap.last_op, HW_APP_WS_PONG, "WS PONG reply");
	CHECK_EQ(hw_app_registry_dispatch_ws(reg, &wsconn,
	                                     &(hw_app_ws_frame){HW_APP_WS_TEXT, (const uint8_t *)"ping", 4}),
	         1, "WS TEXT");
	CHECK_EQ(wscap.send_count, 2, "WS send count");
	CHECK_EQ(hw_app_registry_dispatch_ws(reg, &wsconn, &(hw_app_ws_frame){HW_APP_WS_CLOSE, NULL, 0}), 1, "WS CLOSE");

	// 7. Admin auth & /api/theatre/* CRUD
	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.path = "/api/theatre/export";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "export unauth");
	CHECK_EQ(resp.status, 401, "export 401");
	hw_app_http_resp_free(&resp);

	hw_app_header user_ck[1] = {{"Cookie", "session=user_secret"}};
	hw_app_http_resp_init(&resp);
	req.headers = user_ck;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "export non-admin");
	CHECK_EQ(resp.status, 403, "export 403");
	hw_app_http_resp_free(&resp);

	hw_app_header adm_ck[1] = {{"Cookie", "session=adm_secret"}};
	hw_app_http_resp_init(&resp);
	req.headers = adm_ck;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "export admin");
	CHECK_EQ(resp.status, 200, "export 200");
	CHECK(has_resp_header(&resp, "Content-Disposition: attachment; filename=\"theatre.json\""), "export disposition");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "POST";
	req.path = "/api/theatre/";
	const uint8_t create_json[] =
	    "{\"name\":\"New Game\",\"type\":\"embed\",\"src\":\"https://example.com/\",\"category\":[\"action\"],\"controls\":[]}";
	req.body = create_json;
	req.body_len = sizeof(create_json) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "POST /api/theatre/");
	CHECK_EQ(resp.status, 201, "create 201");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "POST";
	req.path = "/api/theatre/import";
	const uint8_t imp_json[] =
	    "{\"entries\":[{\"id\":\"imp1\",\"name\":\"Imported\",\"type\":\"embed\",\"src\":\"https://x.test/\",\"category\":[\"puzzle\"],\"controls\":[]}],\"prune\":true}";
	req.body = imp_json;
	req.body_len = sizeof(imp_json) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "POST /api/theatre/import");
	CHECK_EQ(resp.status, 200, "import 200");
	CHECK(strstr((const char *)resp.body, "\"imported\":1") != NULL, "import count");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "PUT";
	req.path = "/api/theatre/gba1/plays";
	req.body = NULL;
	req.body_len = 0;
	req.headers = NULL;
	req.header_count = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "PUT /api/theatre/gba1/plays");
	CHECK_EQ(resp.status, 200, "put plays 200");
	CHECK_EQ(pg_st.play_count, 2, "play count 2");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.path = "/api/theatre/gba1";
	req.headers = adm_ck;
	req.header_count = 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /api/theatre/gba1");
	CHECK_EQ(resp.status, 200, "admin show 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "PATCH";
	req.path = "/api/theatre/gba1";
	const uint8_t patch_json[] = "{\"name\":\"Updated Game\",\"plays\":5}";
	req.body = patch_json;
	req.body_len = sizeof(patch_json) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "PATCH /api/theatre/gba1");
	CHECK_EQ(resp.status, 200, "admin patch 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "DELETE";
	req.path = "/api/theatre/gba1";
	req.body = NULL;
	req.body_len = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "DELETE /api/theatre/gba1");
	CHECK_EQ(resp.status, 200, "admin delete 200");
	hw_app_http_resp_free(&resp);

	/* Admin thumbnail upload + delete */
	hw_app_http_resp_init(&resp);
	req.method = "PUT";
	req.path = "/api/theatre/gba1/thumbnail";
	const uint8_t webp_bytes[] = "RIFF\x10\x00\x00\x00WEBPVP8 \x00\x00\x00\x00";
	req.body = webp_bytes;
	req.body_len = sizeof(webp_bytes) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "PUT thumbnail");
	CHECK_EQ(resp.status, 200, "PUT thumbnail 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "DELETE";
	req.path = "/api/theatre/gba1/thumbnail";
	req.body = NULL;
	req.body_len = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "DELETE thumbnail");
	CHECK_EQ(resp.status, 200, "DELETE thumbnail 200");
	hw_app_http_resp_free(&resp);

	/* Admin login with scrypt verification */
	hw_app_http_resp_init(&resp);
	req.method = "POST";
	req.path = "/admin/login";
	req.headers = NULL;
	req.header_count = 0;
	const uint8_t login_form[] = "email=admin%40holyunb.locker&password=adminpass123";
	req.body = login_form;
	req.body_len = sizeof(login_form) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "POST /admin/login");
	CHECK_EQ(resp.status, 302, "admin login 302");
	CHECK(has_resp_header(&resp, "Set-Cookie: session="), "admin session cookie set");
	hw_app_http_resp_free(&resp);

	// 8. Site utility endpoints (/robots.txt, /manifest.json, /pro/*, /api/cloakicon, /api/search, /uv)
	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.path = "/robots.txt";
	req.body = NULL;
	req.body_len = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /robots.txt main");
	CHECK_EQ(resp.status, 200, "robots 200");
	CHECK(strstr((const char *)resp.body, "Allow: /") != NULL, "robots Allow /");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.host = "alt.example.com";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /robots.txt alt");
	CHECK(strstr((const char *)resp.body, "Disallow: /") != NULL, "robots alt Disallow /");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/manifest.json";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /manifest.json alt");
	CHECK_EQ(resp.status, 404, "manifest alt 404");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.host = "holyunb.locker";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /manifest.json main");
	CHECK_EQ(resp.status, 200, "manifest main 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/pro/dashboard";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /pro/dashboard");
	CHECK_EQ(resp.status, 400, "accounts disabled 400");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/api/cloakicon";
	req.query = "https%3A%2F%2F127.0.0.1%2Ffavicon.ico";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /api/cloakicon SSRF");
	CHECK_EQ(resp.status, 403, "SSRF loopback blocked");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "POST";
	req.path = "/api/search";
	req.query = NULL;
	const uint8_t sform[] = "q=hello&provider=ddg";
	req.body = sform;
	req.body_len = sizeof(sform) - 1;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "POST /api/search");
	CHECK_EQ(resp.status, 200, "search 200");
	CHECK(strcmp((const char *)resp.body, "[]") == 0, "search offline empty array");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.method = "GET";
	req.path = "/uv";
	req.body = NULL;
	req.body_len = 0;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /uv");
	CHECK_EQ(resp.status, 200, "/uv 200");
	CHECK(strstr((const char *)resp.body, "siteConfig") != NULL, "/uv siteConfig");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/sj";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /sj");
	CHECK_EQ(resp.status, 200, "/sj 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/flash";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /flash");
	CHECK_EQ(resp.status, 200, "/flash 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/hub/action";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/action");
	CHECK_EQ(resp.status, 200, "/hub/action 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/settings/uv";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /settings/uv");
	CHECK_EQ(resp.status, 200, "/settings/uv 200");
	hw_app_http_resp_free(&resp);

	hw_app_http_resp_init(&resp);
	req.path = "/api/bare/";
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /api/bare/");
	CHECK_EQ(resp.status, 501, "/api/bare/ 501");
	hw_app_http_resp_free(&resp);

	/* Opaque asset path for fg routes to fg_dir */
	char fg_asset[768];
	CHECK_EQ(w2_create_hu_asset_path(&rmap, "./html5/fg/index.html", fg_asset, sizeof(fg_asset)), 0, "fg asset path");
	hw_app_http_resp_init(&resp);
	req.path = fg_asset;
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET opaque fg asset");
	CHECK_EQ(resp.status, 200, "opaque fg asset 200");
	CHECK(strstr((const char *)resp.body, "<h1>fg</h1>") != NULL, "opaque fg body");
	hw_app_http_resp_free(&resp);

	/* 9. Reload & destroy */
	CHECK_EQ(hw_app_registry_reload_all(reg, err, sizeof(err)), 0, "on_reload");
	hw_app_registry_free(reg);
	rm_tree(tmp_root);
}

static void test_astro_templates_and_host_cors(void) {
	char tmp_root[] = "/tmp/w2_tpl_test_XXXXXX";
	CHECK(mkdtemp(tmp_root) != NULL, "mkdtemp templates");
	char fg_dir[256];
	snprintf(fg_dir, sizeof(fg_dir), "%s/fg", tmp_root);
	mkdir(fg_dir, 0755);
	char fg_idx[300];
	snprintf(fg_idx, sizeof(fg_idx), "%s/index.html", fg_dir);
	write_tmp_file(fg_idx, "<h1>fg</h1>", 11);

	mock_pg_state pg_st;
	memset(&pg_st, 0, sizeof(pg_st));
	pg_st.admin_exists = true;
	hw_app_pg_pool pg_pool = {.impl = &pg_st, .ops = &K_MOCK_PG_OPS, .owns_impl = 0};

	char arg[1024];
	snprintf(arg, sizeof(arg),
	         "dist=/home/dev/src/website2/dist/client templates=%s/c/templates "
	         "fg_dir=%s main_website=holyunb.locker host_cors=true",
	         "/home/dev/src/website2", fg_dir);

	hw_app_host_ctx host = {
	    .abi_version = HW_APP_ABI_VERSION,
	    .redis = NULL,
	    .pg = &pg_pool,
	    .now_ms = mock_now_ms,
	    .wall_sec = mock_wall_sec,
	    .clock_ud = NULL,
	    .arg = arg,
	};

	hw_app_registry *reg = hw_app_registry_new();
	CHECK(reg != NULL, "tpl registry new");
	char err[256] = "";
	CHECK_EQ(hw_app_registry_load_so(reg, WEBSITE2_MODULE_DIR, "website2", &host, err, sizeof(err)), 0,
	         "load_so with templates");

	hw_app_http_resp resp;
	hw_app_http_req req = {.method = "GET", .path = "/hub/all", .host = "holyunb.locker", .client_ip = "1.2.3.4"};

	/* Real Astro template for /hub/all with night theme + cloak + live PG cards */
	hw_app_header ck_hdrs[1] = {{"Cookie", "theme=night; engine=2; srch=0; cloak=title%3DClasses%26icon%3D"}};
	req.headers = ck_hdrs;
	req.header_count = 1;
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/all template");
	CHECK_EQ(resp.status, 200, "/hub/all 200");
	CHECK(strstr((const char *)resp.body, "data-theme=\"night\"") != NULL, "/hub/all theme=night");
	CHECK(strstr((const char *)resp.body, "<title>Classes</title>") != NULL, "/hub/all cloak title");
	CHECK(strstr((const char *)resp.body, "href=\"data:,\"") != NULL, "/hub/all empty cloak icon");
	CHECK(strstr((const char *)resp.body, "id=\"theatreItems\"") != NULL, "/hub/all #theatreItems");
	CHECK(strstr((const char *)resp.body, "Advance Game") != NULL, "/hub/all PG game card");
	CHECK(strstr((const char *)resp.body, "_siteConfig_ka1xe_1") != NULL, "/hub/all _siteConfig_ class");
	CHECK(strstr((const char *)resp.body, "id=\"eckey\"") != NULL, "/hub/all #eckey");
	CHECK(strstr((const char *)resp.body, "/_astro/BgEaWQsp.js") != NULL, "/hub/all Astro JS chunk");
	hw_app_http_resp_free(&resp);

	/* /hub/ popular sections */
	req.headers = NULL;
	req.header_count = 0;
	req.path = "/hub/";
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/ template");
	CHECK_EQ(resp.status, 200, "/hub/ 200");
	CHECK(strstr((const char *)resp.body, "<section class=\"_expand_1iita_13\">") != NULL, "/hub/ section");
	CHECK(strstr((const char *)resp.body, "Advance Game") != NULL, "/hub/ game card");
	hw_app_http_resp_free(&resp);

	/* /hub/?v=<launchToken> TheatrePlayer */
	w2_ctx fake_ctx;
	memset(&fake_ctx, 0, sizeof(fake_ctx));
	w2_config_load(&fake_ctx.cfg, arg);
	(void)w2_load_proxy_build(&fake_ctx);
	w2_route_map rmap;
	w2_route_map_build(&fake_ctx, fake_ctx.build.seed, &rmap);
	char launch_path[768];
	CHECK_EQ(w2_create_hu_launch_path(&rmap, "gba1", launch_path, sizeof(launch_path)), 0, "gba1 launch");
	const char *qpart = strchr(launch_path, '?');
	CHECK(qpart != NULL, "launch query");

	req.path = "/hub/";
	req.query = qpart ? qpart + 1 : NULL;
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/?v=... TheatrePlayer");
	CHECK_EQ(resp.status, 200, "/hub/?v= 200");
	CHECK(strstr((const char *)resp.body, "id=\"gameData\"") != NULL, "player #gameData");
	CHECK(strstr((const char *)resp.body, "\"id\":\"gba1\"") != NULL, "player gba1 JSON");
	CHECK(strstr((const char *)resp.body, "id=\"openControls\"") != NULL, "player #openControls");
	CHECK(strstr((const char *)resp.body, "<h3 class=\"_name_1970w_70\">Advance Game</h3>") != NULL,
	      "player title");
	hw_app_http_resp_free(&resp);

	/* /hub/<game_id> and unknown /hub/missing404 */
	req.query = NULL;
	req.path = "/hub/gba1";
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/gba1 direct");
	CHECK_EQ(resp.status, 200, "/hub/gba1 200");
	CHECK(strstr((const char *)resp.body, "\"id\":\"gba1\"") != NULL, "/hub/gba1 JSON");
	hw_app_http_resp_free(&resp);

	req.path = "/hub/missing404";
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /hub/missing404");
	CHECK_EQ(resp.status, 404, "/hub/missing404 404");
	CHECK(strstr((const char *)resp.body, "Not Found") != NULL, "/hub/missing404 Astro 404 template");
	hw_app_http_resp_free(&resp);

	/* /hub/action, /hub/apps, /hub/favorites, /settings/, /settings/uv, /settings/tabcloak, /uv, /sj, /flash */
	const char *tpl_paths[] = {
	    "/hub/action", "/hub/apps", "/hub/favorites", "/settings/", "/settings/tabcloak", "/uv", "/sj", "/flash",
	};
	for (size_t i = 0; i < sizeof(tpl_paths) / sizeof(tpl_paths[0]); i++) {
		req.path = tpl_paths[i];
		hw_app_http_resp_init(&resp);
		CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, tpl_paths[i]);
		CHECK_EQ(resp.status, 200, tpl_paths[i]);
		CHECK(resp.body_len > 400, "real template body size");
		hw_app_http_resp_free(&resp);
	}

	/* /settings/uv reflects cookies */
	req.path = "/settings/uv";
	req.headers = ck_hdrs;
	req.header_count = 1;
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /settings/uv cookies");
	CHECK_EQ(resp.status, 200, "/settings/uv 200");
	CHECK(strstr((const char *)resp.body, "<span data-ts-name><span>Scramjet</span></span>") != NULL,
	      "/settings/uv engine=2 -> Scramjet");
	CHECK(strstr((const char *)resp.body, "<span data-ts-name><span>Google</span></span>") != NULL,
	      "/settings/uv srch=0 -> Google");
	hw_app_http_resp_free(&resp);

	/* host_cors=true suppresses duplicate Access-Control-Allow-Origin: * */
	req.headers = NULL;
	req.header_count = 0;
	req.path = "/v1/games/";
	req.query = "limit=1";
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /v1/games/ host_cors");
	CHECK_EQ(resp.status, 200, "/v1/games/ 200");
	CHECK(!has_resp_header(&resp, "Access-Control-Allow-Origin:"), "no duplicate ACAO when host_cors=true");
	hw_app_http_resp_free(&resp);

	/* Non-main host gets noindex */
	req.path = "/uv";
	req.query = NULL;
	req.host = "alt.example.org";
	hw_app_http_resp_init(&resp);
	CHECK_EQ(hw_app_registry_dispatch_http(reg, &req, &resp), 1, "GET /uv alt host");
	CHECK(has_resp_header(&resp, "X-Robots-Tag: noindex"), "alt host X-Robots-Tag");
	CHECK(strstr((const char *)resp.body, "<meta name=\"robots\" content=\"noindex\">") != NULL,
	      "alt host meta noindex");
	hw_app_http_resp_free(&resp);

	hw_app_registry_free(reg);
	rm_tree(tmp_root);
}

int main(void) {
	test_crypto_and_cloak();
	test_registry_and_routes();
	test_astro_templates_and_host_cors();
	printf("website2 C11 tests: %d checks, %d failures\n", g_tests_run, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}
