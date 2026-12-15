// routes_theatre.c - Postgres-backed Theatre API (/v1/games/*, /v2/*, /api/theatre/*, HU opaque routes)
//                    and session/admin authentication.
#define _POSIX_C_SOURCE 200809L

#include "state.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct category_def {
	const char *id;
	const char *name;
} category_def;

static const category_def K_CATEGORIES[] = {
    {"action", "Action"},
    {"platformer", "Platformer"},
    {"shooter", "Shooter"},
    {"rpg", "RPG"},
    {"sandbox", "Sandbox"},
    {"survival", "Survival"},
    {"sports", "Sports"},
    {"puzzle", "Puzzle"},
    {"app", "Apps"},
};

static const char *const K_THEATRE_TYPES[] = {
    "emulator.nes",
    "emulator.gba",
    "emulator.n64",
    "emulator.genesis",
    "flash",
    "embed",
    "proxy",
};

static bool valid_category(const char *s) {
	for (size_t i = 0; i < sizeof(K_CATEGORIES) / sizeof(K_CATEGORIES[0]); i++) {
		if (strcmp(K_CATEGORIES[i].id, s) == 0) return true;
	}
	return false;
}

static bool valid_type(const char *s) {
	for (size_t i = 0; i < sizeof(K_THEATRE_TYPES) / sizeof(K_THEATRE_TYPES[0]); i++) {
		if (strcmp(K_THEATRE_TYPES[i], s) == 0) return true;
	}
	return false;
}

static bool valid_theatre_id(const char *id) {
	if (!id || !*id || strlen(id) > 64) return false;
	for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		      *p == '-' || *p == '_')) {
			return false;
		}
	}
	return true;
}

/* ---- Auth / Session helpers ------------------------------------------------------------------ */

bool w2_resolve_user(const w2_ctx *ctx, const hw_app_http_req *req, w2_user *out) {
	memset(out, 0, sizeof(*out));
	char secret[128];
	if (!w2_cookie_get(req, "session", secret, sizeof(secret)) || !secret[0]) return false;

	const char *p[1] = {secret};
	hw_app_pg_result res;
	if (w2_pg_exec(ctx,
	               "SELECT u.id, u.email, u.admin, "
	               "EXISTS(SELECT 1 FROM ban b WHERE b.user_id = u.id AND (b.expires IS NULL OR b.expires > NOW())) AS banned "
	               "FROM session s JOIN users u ON u.id = s.user_id WHERE s.secret = $1 LIMIT 1",
	               1, p, &res) != 0) {
		return false;
	}
	if (res.row_count == 0) {
		w2_pg_free(&res);
		return false;
	}
	const char *uid_s = w2_pg_val(&res, 0, 0);
	const char *email_s = w2_pg_val(&res, 0, 1);
	const char *admin_s = w2_pg_val(&res, 0, 2);
	const char *banned_s = w2_pg_val(&res, 0, 3);
	out->id = uid_s ? strtoll(uid_s, NULL, 10) : 0;
	snprintf(out->email, sizeof(out->email), "%s", email_s ? email_s : "");
	out->admin = admin_s && (admin_s[0] == 't' || admin_s[0] == '1');
	out->banned = banned_s && (banned_s[0] == 't' || banned_s[0] == '1');
	snprintf(out->session_secret, sizeof(out->session_secret), "%s", secret);
	w2_pg_free(&res);
	return out->id > 0;
}

bool w2_require_theatre_admin(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp, w2_user *out) {
	w2_user u;
	if (!w2_resolve_user(ctx, req, &u)) {
		w2_resp_error(resp, 401, "Login required");
		return false;
	}
	if (!u.admin || u.banned) {
		w2_resp_error(resp, 403, "Admin access required");
		return false;
	}
	if (out) *out = u;
	return true;
}

int w2_count_admins(const w2_ctx *ctx) {
	hw_app_pg_result res;
	if (w2_pg_exec(ctx, "SELECT COUNT(*) FROM users WHERE admin = true", 0, NULL, &res) != 0) {
		return -1;
	}
	int count = 0;
	if (res.row_count > 0) {
		const char *v = w2_pg_val(&res, 0, 0);
		if (v) count = atoi(v);
	}
	w2_pg_free(&res);
	return count;
}

bool w2_can_bootstrap_admin(const w2_ctx *ctx) {
	if (!ctx->cfg.admin_signup_enabled) return false;
	return w2_count_admins(ctx) == 0;
}

/* ---- Query parser (src/lib/huQuery.ts) ------------------------------------------------------- */

typedef struct hu_list_opts {
	bool has_q;
	char q[256];
	char sort[32];
	char order[8];
	bool has_limit;
	int limit;
	bool has_page;
	int page;
	bool has_offset;
	int offset;
	bool has_limit_per_group;
	int limit_per_group;
	bool group_by_category;
	char category[32][32];
	size_t category_count;
	char type[16][32];
	size_t type_count;
	char ids[128][64];
	size_t id_count;
	bool include_hidden;
} hu_list_opts;

static bool is_allowed_query_key(const char *k) {
	static const char *const keys[] = {
	    "q",     "search", "order",         "sort",    "limit", "page", "offset",
	    "limitPerGroup",   "groupBy",       "seed",    "category", "type", "ids", "includeHidden",
	};
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (strcmp(keys[i], k) == 0) return true;
	}
	return false;
}

static bool parse_nonneg_int(const char *s, int *out) {
	if (!s || !*s) return false;
	for (const char *p = s; *p; p++) {
		if (*p < '0' || *p > '9') return false;
	}
	errno = 0;
	long v = strtol(s, NULL, 10);
	if (errno != 0 || v < 0 || v > 1000000) return false;
	*out = (int)v;
	return true;
}

static size_t split_csv(const char *s, char (*arr)[32], size_t max_items) {
	if (!s || !*s) return 0;
	size_t count = 0;
	const char *p = s;
	while (*p && count < max_items) {
		const char *comma = strchr(p, ',');
		size_t len = comma ? (size_t)(comma - p) : strlen(p);
		while (len > 0 && (*p == ' ' || *p == '\t')) {
			p++;
			len--;
		}
		while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
		if (len > 0 && len < 32) {
			memcpy(arr[count], p, len);
			arr[count][len] = '\0';
			count++;
		}
		if (!comma) break;
		p = comma + 1;
	}
	return count;
}

static size_t split_csv_ids(const char *s, char (*arr)[64], size_t max_items) {
	if (!s || !*s) return 0;
	size_t count = 0;
	const char *p = s;
	while (*p && count < max_items) {
		const char *comma = strchr(p, ',');
		size_t len = comma ? (size_t)(comma - p) : strlen(p);
		while (len > 0 && (*p == ' ' || *p == '\t')) {
			p++;
			len--;
		}
		while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
		if (len > 0 && len < 64) {
			memcpy(arr[count], p, len);
			arr[count][len] = '\0';
			count++;
		}
		if (!comma) break;
		p = comma + 1;
	}
	return count;
}

static bool parse_hu_list_query(const char *query, bool allow_hidden, hu_list_opts *opts, char *err, size_t err_cap) {
	memset(opts, 0, sizeof(*opts));
	snprintf(opts->order, sizeof(opts->order), "desc");

	if (query && *query) {
		const char *p = (*query == '?') ? query + 1 : query;
		while (*p) {
			const char *amp = strchr(p, '&');
			size_t plen = amp ? (size_t)(amp - p) : strlen(p);
			if (plen > 0) {
				const char *eq = memchr(p, '=', plen);
				size_t nlen = eq ? (size_t)(eq - p) : plen;
				char key[64];
				if (nlen >= sizeof(key) || w2_url_decode(p, nlen, key, sizeof(key)) != 0) {
					snprintf(err, err_cap, "Invalid query key");
					return false;
				}
				if (!is_allowed_query_key(key)) {
					snprintf(err, err_cap, "Unknown query key: %s", key);
					return false;
				}
			}
			if (!amp) break;
			p = amp + 1;
		}
	}

	char q_val[256] = "", search_val[256] = "";
	bool has_q = w2_query_get(query, "q", q_val, sizeof(q_val));
	bool has_search = w2_query_get(query, "search", search_val, sizeof(search_val));
	if (has_q || has_search) {
		opts->has_q = true;
		snprintf(opts->q, sizeof(opts->q), "%s", has_q ? q_val : search_val);
	}

	char sort_val[16] = "";
	if (w2_query_get(query, "sort", sort_val, sizeof(sort_val))) {
		if (strcmp(sort_val, "popular") == 0) {
			snprintf(opts->sort, sizeof(opts->sort), "plays");
		} else if (strcmp(sort_val, "new") == 0) {
			snprintf(opts->sort, sizeof(opts->sort), "index");
		} else if (strcmp(sort_val, "index") == 0 || strcmp(sort_val, "name") == 0 ||
		           strcmp(sort_val, "plays") == 0 || strcmp(sort_val, "relevance") == 0 ||
		           strcmp(sort_val, "random") == 0) {
			snprintf(opts->sort, sizeof(opts->sort), "%s", sort_val);
		} else {
			snprintf(err, err_cap, "Unsupported sort: %s", sort_val);
			return false;
		}
	} else {
		snprintf(opts->sort, sizeof(opts->sort), "%s", opts->has_q ? "relevance" : "plays");
	}

	char order_val[8] = "";
	if (w2_query_get(query, "order", order_val, sizeof(order_val))) {
		if (strcmp(order_val, "asc") != 0 && strcmp(order_val, "desc") != 0) {
			snprintf(err, err_cap, "Unsupported order: %s", order_val);
			return false;
		}
		snprintf(opts->order, sizeof(opts->order), "%s", order_val);
	}

	char num_buf[64];
	if (w2_query_get(query, "limit", num_buf, sizeof(num_buf))) {
		if (!parse_nonneg_int(num_buf, &opts->limit)) {
			snprintf(err, err_cap, "limit must be a positive integer.");
			return false;
		}
		opts->has_limit = true;
	}
	if (w2_query_get(query, "page", num_buf, sizeof(num_buf))) {
		if (!parse_nonneg_int(num_buf, &opts->page)) {
			snprintf(err, err_cap, "page must be a positive integer.");
			return false;
		}
		if (opts->page < 1) {
			snprintf(err, err_cap, "page must be at least 1.");
			return false;
		}
		opts->has_page = true;
	}
	if (w2_query_get(query, "offset", num_buf, sizeof(num_buf))) {
		if (!parse_nonneg_int(num_buf, &opts->offset)) {
			snprintf(err, err_cap, "offset must be a positive integer.");
			return false;
		}
		opts->has_offset = true;
	}
	if (w2_query_get(query, "limitPerGroup", num_buf, sizeof(num_buf))) {
		if (!parse_nonneg_int(num_buf, &opts->limit_per_group)) {
			snprintf(err, err_cap, "limitPerGroup must be a positive integer.");
			return false;
		}
		opts->has_limit_per_group = true;
	}

	char list_buf[1024];
	if (w2_query_get(query, "category", list_buf, sizeof(list_buf))) {
		opts->category_count = split_csv(list_buf, opts->category, 32);
		for (size_t i = 0; i < opts->category_count; i++) {
			if (!valid_category(opts->category[i])) {
				snprintf(err, err_cap, "Unknown category: %s", opts->category[i]);
				return false;
			}
		}
	}
	if (w2_query_get(query, "type", list_buf, sizeof(list_buf))) {
		opts->type_count = split_csv(list_buf, opts->type, 16);
		for (size_t i = 0; i < opts->type_count; i++) {
			if (!valid_type(opts->type[i])) {
				snprintf(err, err_cap, "Unknown type: %s", opts->type[i]);
				return false;
			}
		}
	}
	if (w2_query_get(query, "ids", list_buf, sizeof(list_buf))) {
		opts->id_count = split_csv_ids(list_buf, opts->ids, 128);
	}

	char group_buf[32];
	if (w2_query_get(query, "groupBy", group_buf, sizeof(group_buf))) {
		if (strcmp(group_buf, "category") != 0) {
			snprintf(err, err_cap, "Unsupported groupBy: %s", group_buf);
			return false;
		}
		opts->group_by_category = true;
		if (!opts->has_limit_per_group) {
			snprintf(err, err_cap, "limitPerGroup is required when groupBy is set.");
			return false;
		}
		if (opts->has_limit || opts->has_offset || opts->has_page) {
			snprintf(err, err_cap, "page, limit, and offset cannot be used with groupBy.");
			return false;
		}
	} else if (opts->has_limit_per_group) {
		snprintf(err, err_cap, "groupBy is required when limitPerGroup is set.");
		return false;
	}

	if (strcmp(opts->sort, "relevance") == 0 && !opts->has_q) {
		snprintf(err, err_cap, "sort=relevance requires q or search.");
		return false;
	}

	char hidden_buf[16];
	if (allow_hidden && w2_query_get(query, "includeHidden", hidden_buf, sizeof(hidden_buf)) &&
	    strcmp(hidden_buf, "true") == 0) {
		opts->include_hidden = true;
	}

	if (opts->has_page && !opts->has_offset) {
		int page_size = opts->has_limit ? opts->limit : 24;
		opts->offset = (opts->page - 1) * page_size;
		opts->has_offset = true;
	}
	return true;
}

/* ---- JSON formatting for theatre rows -------------------------------------------------------- */

static void append_pg_array_literal(w2_buf *b, const char *const *items, size_t count) {
	w2_buf_append_char(b, '{');
	for (size_t i = 0; i < count; i++) {
		if (i > 0) w2_buf_append_char(b, ',');
		w2_buf_append_char(b, '"');
		for (const char *p = items[i]; *p; p++) {
			if (*p == '"' || *p == '\\') w2_buf_append_char(b, '\\');
			w2_buf_append_char(b, *p);
		}
		w2_buf_append_char(b, '"');
	}
	w2_buf_append_char(b, '}');
}

static void append_categories_array(w2_buf *b, const char *cat_csv, char *first_out, size_t first_cap) {
	w2_buf_append_char(b, '[');
	bool first = true;
	if (first_out && first_cap > 0) first_out[0] = '\0';
	if (cat_csv && *cat_csv) {
		const char *p = cat_csv;
		while (*p) {
			const char *comma = strchr(p, ',');
			size_t len = comma ? (size_t)(comma - p) : strlen(p);
			char item[64];
			if (len >= sizeof(item)) len = sizeof(item) - 1;
			memcpy(item, p, len);
			item[len] = '\0';
			if (!first) w2_buf_append_char(b, ',');
			w2_buf_append_json_str(b, item);
			if (first && first_out && first_cap > 0) snprintf(first_out, first_cap, "%s", item);
			first = false;
			if (!comma) break;
			p = comma + 1;
		}
	}
	w2_buf_append_char(b, ']');
}

static void append_controls_raw(w2_buf *b, const char *controls) {
	if (controls && controls[0] == '[' && w2_json_validate((const uint8_t *)controls, strlen(controls))) {
		w2_buf_append_str(b, controls);
	} else {
		w2_buf_append_str(b, "[]");
	}
}

static void append_public_game_min(w2_buf *b, const hw_app_pg_result *res, size_t row,
                                   const w2_route_map *routes, int rank) {
	const char *id = w2_pg_val(res, row, 0);
	const char *name = w2_pg_val(res, row, 1);
	const char *cat = w2_pg_val(res, row, 2);
	const char *type = w2_pg_val(res, row, 3);
	const char *src = w2_pg_val(res, row, 4);
	const char *controls = w2_pg_val(res, row, 5);
	const char *plays_s = w2_pg_val(res, row, 6);
	const char *hidden_s = w2_pg_val(res, row, 7);

	char first_cat[64] = "";
	w2_buf cats_buf;
	w2_buf_init(&cats_buf);
	append_categories_array(&cats_buf, cat, first_cat, sizeof(first_cat));

	char img_path[768] = "", launch_path[768] = "";
	(void)w2_create_hu_image_path(routes, id ? id : "", img_path, sizeof(img_path));
	(void)w2_create_hu_launch_path(routes, id ? id : "", launch_path, sizeof(launch_path));

	w2_buf_append_str(b, "{\"id\":");
	w2_buf_append_json_str(b, id ? id : "");
	w2_buf_append_str(b, ",\"name\":");
	w2_buf_append_json_str(b, name ? name : "");
	if (first_cat[0]) {
		w2_buf_append_str(b, ",\"category\":");
		w2_buf_append_json_str(b, first_cat);
	}
	w2_buf_append_str(b, ",\"categories\":");
	w2_buf_append_str(b, cats_buf.data ? cats_buf.data : "[]");
	w2_buf_append_str(b, ",\"type\":");
	w2_buf_append_json_str(b, type ? type : "");
	w2_buf_append_str(b, ",\"src\":");
	w2_buf_append_json_str(b, src ? src : "");
	w2_buf_append_str(b, ",\"controls\":");
	append_controls_raw(b, controls);
	if (rank > 0) {
		w2_buf_appendf(b, ",\"rank\":%d", rank);
	}
	if (plays_s) {
		w2_buf_appendf(b, ",\"plays\":%lld", strtoll(plays_s, NULL, 10));
	}
	if (hidden_s) {
		w2_buf_appendf(b, ",\"hidden\":%s", (hidden_s[0] == 't' || hidden_s[0] == '1') ? "true" : "false");
	}
	w2_buf_append_str(b, ",\"imagePath\":");
	w2_buf_append_json_str(b, img_path);
	w2_buf_append_str(b, ",\"launchPath\":");
	w2_buf_append_json_str(b, launch_path);
	w2_buf_append_char(b, '}');
	w2_buf_free(&cats_buf);
}

static void append_public_game_full(w2_buf *b, const hw_app_pg_result *res, size_t row,
                                    const w2_route_map *routes, bool include_admin_fields) {
	const char *id = w2_pg_val(res, row, 0);
	const char *name = w2_pg_val(res, row, 1);
	const char *cat = w2_pg_val(res, row, 2);
	const char *type = w2_pg_val(res, row, 3);
	const char *src = w2_pg_val(res, row, 4);
	const char *controls = w2_pg_val(res, row, 5);
	const char *plays_s = w2_pg_val(res, row, 6);
	const char *hidden_s = w2_pg_val(res, row, 7);

	char first_cat[64] = "";
	w2_buf cats_buf;
	w2_buf_init(&cats_buf);
	append_categories_array(&cats_buf, cat, first_cat, sizeof(first_cat));

	char img_path[768] = "", launch_path[768] = "", asset_path[768] = "";
	(void)w2_create_hu_image_path(routes, id ? id : "", img_path, sizeof(img_path));
	(void)w2_create_hu_launch_path(routes, id ? id : "", launch_path, sizeof(launch_path));
	bool has_asset = (src && strncmp(src, "./", 2) == 0 &&
	                  w2_create_hu_asset_path(routes, src, asset_path, sizeof(asset_path)) == 0);
	bool is_emu = (type && strncmp(type, "emulator", 8) == 0);

	w2_buf_append_str(b, "{\"id\":");
	w2_buf_append_json_str(b, id ? id : "");
	w2_buf_append_str(b, ",\"name\":");
	w2_buf_append_json_str(b, name ? name : "");
	if (include_admin_fields) {
		w2_buf_append_str(b, ",\"category\":");
		w2_buf_append_str(b, cats_buf.data ? cats_buf.data : "[]");
		w2_buf_appendf(b, ",\"plays\":%lld,\"hidden\":%s",
		               plays_s ? strtoll(plays_s, NULL, 10) : 0LL,
		               (hidden_s && (hidden_s[0] == 't' || hidden_s[0] == '1')) ? "true" : "false");
	} else {
		if (first_cat[0]) {
			w2_buf_append_str(b, ",\"category\":");
			w2_buf_append_json_str(b, first_cat);
		}
		w2_buf_append_str(b, ",\"categories\":");
		w2_buf_append_str(b, cats_buf.data ? cats_buf.data : "[]");
	}
	w2_buf_append_str(b, ",\"type\":");
	w2_buf_append_json_str(b, type ? type : "");
	w2_buf_append_str(b, ",\"controls\":");
	append_controls_raw(b, controls);
	w2_buf_append_str(b, ",\"src\":");
	w2_buf_append_json_str(b, src ? src : "");
	if (!include_admin_fields) {
		w2_buf_append_str(b, ",\"imagePath\":");
		w2_buf_append_json_str(b, img_path);
		w2_buf_append_str(b, ",\"launchPath\":");
		w2_buf_append_json_str(b, launch_path);
		if (has_asset) {
			w2_buf_append_str(b, ",\"assetPath\":");
			w2_buf_append_json_str(b, asset_path);
		}
		if (is_emu) {
			w2_buf_append_str(b, ",\"playerPath\":");
			w2_buf_append_json_str(b, routes->webretro_path);
		}
	}
	w2_buf_append_char(b, '}');
	w2_buf_free(&cats_buf);
}

/* ---- Theatre SQL queries --------------------------------------------------------------------- */

static int run_theatre_list_query(const w2_ctx *ctx, const hu_list_opts *opts, hw_app_pg_result *res) {
	w2_buf sql, conds, order, cat_csv, type_arr, id_arr, upper_q, ilike_q;
	w2_buf_init(&sql);
	w2_buf_init(&conds);
	w2_buf_init(&order);
	w2_buf_init(&cat_csv);
	w2_buf_init(&type_arr);
	w2_buf_init(&id_arr);
	w2_buf_init(&upper_q);
	w2_buf_init(&ilike_q);

	const char *params[16];
	char num_params[4][32];
	int np = 0;

	if (!opts->include_hidden) {
		w2_buf_append_str(&conds, "NOT hidden");
	}
	if (opts->has_limit_per_group) {
		snprintf(num_params[0], sizeof(num_params[0]), "%d", opts->limit_per_group);
		params[np++] = num_params[0];
		if (conds.len > 0) w2_buf_append_str(&conds, " AND ");
		w2_buf_appendf(&conds,
		               "(SELECT COUNT(*) FROM theatre b WHERE string_to_array(b.\"category\", ',') && "
		               "string_to_array(a.\"category\", ',') AND a.\"index\" < b.\"index\") < $%d",
		               np);
	}
	if (opts->id_count > 0) {
		const char *id_ptrs[128];
		for (size_t i = 0; i < opts->id_count; i++) id_ptrs[i] = opts->ids[i];
		append_pg_array_literal(&id_arr, id_ptrs, opts->id_count);
		params[np++] = id_arr.data ? id_arr.data : "{}";
		if (conds.len > 0) w2_buf_append_str(&conds, " AND ");
		w2_buf_appendf(&conds, "id = ANY($%d)", np);
	}
	if (opts->type_count > 0) {
		const char *type_ptrs[16];
		for (size_t i = 0; i < opts->type_count; i++) type_ptrs[i] = opts->type[i];
		append_pg_array_literal(&type_arr, type_ptrs, opts->type_count);
		params[np++] = type_arr.data ? type_arr.data : "{}";
		if (conds.len > 0) w2_buf_append_str(&conds, " AND ");
		w2_buf_appendf(&conds, "type = ANY($%d)", np);
	}
	if (opts->category_count > 0) {
		for (size_t i = 0; i < opts->category_count; i++) {
			if (i > 0) w2_buf_append_char(&cat_csv, ',');
			w2_buf_append_str(&cat_csv, opts->category[i]);
		}
		params[np++] = cat_csv.data ? cat_csv.data : "";
		if (conds.len > 0) w2_buf_append_str(&conds, " AND ");
		w2_buf_appendf(&conds, "string_to_array(category, ',') && string_to_array($%d, ',')", np);
	}

	const char *q_trimmed = opts->q;
	while (opts->has_q && (*q_trimmed == ' ' || *q_trimmed == '\t')) q_trimmed++;
	bool has_search = opts->has_q && *q_trimmed != '\0';
	int sml_idx = 0;

	if (has_search) {
		for (const char *p = q_trimmed; *p; p++) {
			w2_buf_append_char(&upper_q, (char)toupper((unsigned char)*p));
		}
		w2_buf_appendf(&ilike_q, "%%%s%%", q_trimmed);
		params[np++] = upper_q.data ? upper_q.data : "";
		sml_idx = np;
		params[np++] = ilike_q.data ? ilike_q.data : "%%";
		int ilike_idx = np;
		if (conds.len > 0) w2_buf_append_str(&conds, " AND ");
		w2_buf_appendf(&conds, "(name ILIKE $%d OR name %% $%d)", ilike_idx, sml_idx);
	}

	bool asc = (strcmp(opts->order, "asc") == 0);
	if (has_search && strcmp(opts->sort, "relevance") == 0) {
		w2_buf_append_str(&order, asc ? "sml ASC, name ASC" : "sml DESC, plays DESC, name ASC");
	} else if (strcmp(opts->sort, "index") == 0) {
		w2_buf_append_str(&order, asc ? "\"index\" ASC" : "\"index\" DESC");
	} else if (strcmp(opts->sort, "name") == 0) {
		w2_buf_append_str(&order, asc ? "name ASC, id ASC" : "name DESC, id ASC");
	} else if (strcmp(opts->sort, "random") == 0) {
		w2_buf_append_str(&order, "RANDOM()");
	} else {
		w2_buf_append_str(&order, asc ? "plays ASC, id ASC" : "plays DESC, id ASC");
	}

	w2_buf_append_str(&sql,
	                  "SELECT id, name, category, type, src, controls, plays, hidden, count(*) OVER() AS total");
	if (has_search) {
		w2_buf_appendf(&sql, ", similarity(name, $%d) AS sml", sml_idx);
	}
	w2_buf_append_str(&sql, " FROM theatre a");
	if (conds.len > 0) {
		w2_buf_append_str(&sql, " WHERE ");
		w2_buf_append_str(&sql, conds.data);
	}
	w2_buf_append_str(&sql, " ORDER BY ");
	w2_buf_append_str(&sql, order.data);
	if (opts->has_limit) {
		snprintf(num_params[1], sizeof(num_params[1]), "%d", opts->limit);
		params[np++] = num_params[1];
		w2_buf_appendf(&sql, " LIMIT $%d", np);
	}
	if (opts->has_offset) {
		snprintf(num_params[2], sizeof(num_params[2]), "%d", opts->offset);
		params[np++] = num_params[2];
		w2_buf_appendf(&sql, " OFFSET $%d", np);
	}
	w2_buf_append_char(&sql, ';');

	int rc = sql.oom ? -1 : w2_pg_exec(ctx, sql.data, np, params, res);
	w2_buf_free(&sql);
	w2_buf_free(&conds);
	w2_buf_free(&order);
	w2_buf_free(&cat_csv);
	w2_buf_free(&type_arr);
	w2_buf_free(&id_arr);
	w2_buf_free(&upper_q);
	w2_buf_free(&ilike_q);
	return rc;
}

static int handle_list_response(const w2_ctx *ctx, const hu_list_opts *opts, const w2_route_map *routes,
                                hw_app_http_resp *resp, bool add_cors) {
	if (add_cors) w2_resp_apply_cors(ctx, resp);

	if (opts->group_by_category) {
		w2_buf out;
		w2_buf_init(&out);
		w2_buf_append_str(&out, "{\"groups\":[");
		bool first_group = true;
		for (size_t c = 0; c < sizeof(K_CATEGORIES) / sizeof(K_CATEGORIES[0]); c++) {
			hu_list_opts sub = *opts;
			sub.group_by_category = false;
			sub.has_limit_per_group = false;
			sub.has_limit = true;
			sub.limit = opts->limit_per_group;
			sub.has_offset = false;
			sub.has_page = false;
			sub.category_count = 1;
			snprintf(sub.category[0], sizeof(sub.category[0]), "%s", K_CATEGORIES[c].id);

			hw_app_pg_result res;
			if (run_theatre_list_query(ctx, &sub, &res) != 0) {
				w2_buf_free(&out);
				return w2_resp_error(resp, 502, "Theatre database unavailable");
			}
			if (res.row_count > 0) {
				if (!first_group) w2_buf_append_char(&out, ',');
				first_group = false;
				const char *tot_s = w2_pg_val(&res, 0, 8);
				long long total = tot_s ? strtoll(tot_s, NULL, 10) : (long long)res.row_count;
				w2_buf_append_str(&out, "{\"key\":");
				w2_buf_append_json_str(&out, K_CATEGORIES[c].id);
				w2_buf_append_str(&out, ",\"label\":");
				w2_buf_append_json_str(&out, K_CATEGORIES[c].name);
				w2_buf_append_str(&out, ",\"games\":[");
				for (size_t r = 0; r < res.row_count; r++) {
					if (r > 0) w2_buf_append_char(&out, ',');
					append_public_game_min(&out, &res, r, routes, (int)(r + 1));
				}
				w2_buf_appendf(&out, "],\"total\":%lld}", total);
			}
			w2_pg_free(&res);
		}
		w2_buf_append_str(&out, "]}");
		return w2_resp_json_buf(resp, 200, &out);
	}

	hw_app_pg_result res;
	if (run_theatre_list_query(ctx, opts, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable");
	}
	long long total = 0;
	if (res.row_count > 0) {
		const char *tot_s = w2_pg_val(&res, 0, 8);
		total = tot_s ? strtoll(tot_s, NULL, 10) : (long long)res.row_count;
	}
	long long limit = opts->has_limit ? opts->limit : (res.row_count > 0 ? (long long)res.row_count : 1);
	if (limit <= 0) limit = 1;
	long long offset = opts->has_offset ? opts->offset : 0;
	long long page = (offset / limit) + 1;
	long long pages = (total == 0) ? 0 : ((total + limit - 1) / limit);

	w2_buf games_json;
	w2_buf_init(&games_json);
	w2_buf_append_char(&games_json, '[');
	for (size_t r = 0; r < res.row_count; r++) {
		if (r > 0) w2_buf_append_char(&games_json, ',');
		append_public_game_min(&games_json, &res, r, routes, (int)(r + 1));
	}
	w2_buf_append_char(&games_json, ']');
	w2_pg_free(&res);

	w2_buf out;
	w2_buf_init(&out);
	w2_buf_appendf(&out, "{\"total\":%lld,\"page\":%lld,\"pages\":%lld,\"entries\":%s,\"games\":%s}",
	               total, page, pages, games_json.data ? games_json.data : "[]",
	               games_json.data ? games_json.data : "[]");
	w2_buf_free(&games_json);
	return w2_resp_json_buf(resp, 200, &out);
}

static int fetch_single_game(const w2_ctx *ctx, const char *id, bool allow_hidden, hw_app_pg_result *res) {
	const char *p[1] = {id};
	const char *sql = allow_hidden
	                      ? "SELECT id, name, category, type, src, controls, plays, hidden FROM theatre WHERE id = $1 LIMIT 1"
	                      : "SELECT id, name, category, type, src, controls, plays, hidden FROM theatre WHERE id = $1 AND NOT hidden LIMIT 1";
	return w2_pg_exec(ctx, sql, 1, p, res);
}

static int handle_show_game(const w2_ctx *ctx, const char *id, const w2_route_map *routes,
                            hw_app_http_resp *resp, bool add_cors, bool admin_mode) {
	if (add_cors) w2_resp_apply_cors(ctx, resp);
	if (!valid_theatre_id(id)) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	hw_app_pg_result res;
	if (fetch_single_game(ctx, id, admin_mode, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable");
	}
	if (res.row_count == 0) {
		w2_pg_free(&res);
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	w2_buf out;
	w2_buf_init(&out);
	append_public_game_full(&out, &res, 0, routes, admin_mode);
	w2_pg_free(&res);
	return w2_resp_json_buf(resp, 200, &out);
}

static int handle_count_play(const w2_ctx *ctx, const char *id, hw_app_http_resp *resp) {
	if (!ctx->cfg.play_counting_enabled) {
		return w2_resp_json(resp, 200, "{}");
	}
	if (!valid_theatre_id(id)) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	const char *p[1] = {id};
	hw_app_pg_result res;
	if (w2_pg_exec(ctx, "UPDATE theatre SET plays = plays + 1 WHERE id = $1 RETURNING id", 1, p, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable");
	}
	bool found = (res.row_count > 0);
	w2_pg_free(&res);
	if (!found) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	return w2_resp_json(resp, 200, "{}");
}

static int handle_hu_player(const w2_ctx *ctx, const hw_app_http_req *req, const w2_route_map *routes,
                            hw_app_http_resp *resp) {
	(void)w2_resp_add_header(resp, "Cache-Control: private, no-store");
	char token[600], id[128];
	if (!w2_query_get(req->query, "v", token, sizeof(token)) ||
	    !w2_read_hu_launch_id(routes, token, id, sizeof(id)) || !valid_theatre_id(id)) {
		return w2_resp_set_bytes(resp, 404, "text/html; charset=utf-8",
		                         "<!doctype html><title>Not found</title>", 37);
	}
	hw_app_pg_result res;
	if (fetch_single_game(ctx, id, false, &res) != 0) {
		return w2_resp_set_bytes(resp, 502, "text/html; charset=utf-8",
		                         "<!doctype html><title>Unavailable</title>", 39);
	}
	if (res.row_count == 0) {
		w2_pg_free(&res);
		return w2_resp_set_bytes(resp, 404, "text/html; charset=utf-8",
		                         "<!doctype html><title>Not found</title>", 37);
	}
	const char *type = w2_pg_val(&res, 0, 3);
	const char *src = w2_pg_val(&res, 0, 4);
	if (!src || !*src) {
		w2_pg_free(&res);
		return w2_resp_set_bytes(resp, 502, "text/html; charset=utf-8",
		                         "<!doctype html><title>Unavailable</title>", 39);
	}
	const char *host = (req->host && req->host[0]) ? req->host : ctx->cfg.main_website;
	const char *proto = w2_is_https_req(req) ? "https" : "http";
	char launch_url[1400];
	if (strncmp(src, "./", 2) == 0) {
		char asset_path[768];
		if (w2_create_hu_asset_path(routes, src, asset_path, sizeof(asset_path)) != 0) {
			w2_pg_free(&res);
			return w2_resp_error(resp, 500, "Failed to sign asset path");
		}
		snprintf(launch_url, sizeof(launch_url), "%s://%.255s%s", proto, host, asset_path);
	} else {
		snprintf(launch_url, sizeof(launch_url), "%s", src);
	}
	char target[2048];
	if (type && strncmp(type, "emulator", 8) == 0) {
		w2_buf enc;
		w2_buf_init(&enc);
		w2_url_encode(launch_url, &enc);
		snprintf(target, sizeof(target), "%s?rom=%s&core=autodetect",
		         routes->webretro_path, enc.data ? enc.data : "");
		w2_buf_free(&enc);
	} else {
		snprintf(target, sizeof(target), "%s", launch_url);
	}
	w2_pg_free(&res);
	return w2_resp_redirect(resp, 302, target);
}

/* ---- Admin Theatre CRUD & Thumbnails --------------------------------------------------------- */

static int parse_category_field(const uint8_t *body, size_t len, char *out_csv, size_t cap) {
	char *raw = malloc(len + 1);
	if (!raw) return -1;
	int rc = w2_json_get_raw(body, len, "category", raw, len + 1);
	if (rc <= 0) {
		free(raw);
		return rc;
	}
	out_csv[0] = '\0';
	if (raw[0] == '[') {
		w2_buf csv;
		w2_buf_init(&csv);
		const char *p = raw + 1;
		bool first = true;
		while (*p) {
			while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n') p++;
			if (*p == ']' || !*p) break;
			if (*p != '"') {
				w2_buf_free(&csv);
				free(raw);
				return -1;
			}
			p++;
			const char *s = p;
			while (*p && *p != '"') {
				if (*p == '\\' && p[1]) p++;
				p++;
			}
			size_t slen = (size_t)(p - s);
			if (*p == '"') p++;
			if (!first) w2_buf_append_char(&csv, ',');
			w2_buf_append(&csv, s, slen);
			first = false;
		}
		snprintf(out_csv, cap, "%s", csv.data ? csv.data : "");
		w2_buf_free(&csv);
	} else if (raw[0] == '"') {
		(void)w2_json_get_str(body, len, "category", out_csv, cap);
	} else {
		free(raw);
		return -1;
	}
	free(raw);
	return 1;
}

static int parse_controls_field(const uint8_t *body, size_t len, char *out_json, size_t cap) {
	char *raw = malloc(len + 1);
	if (!raw) return -1;
	int rc = w2_json_get_raw(body, len, "controls", raw, len + 1);
	if (rc <= 0) {
		free(raw);
		return rc;
	}
	if (raw[0] == '[') {
		snprintf(out_json, cap, "%s", raw);
	} else if (raw[0] == '"') {
		if (w2_json_get_str(body, len, "controls", out_json, cap) != 1 || out_json[0] != '[') {
			snprintf(out_json, cap, "[]");
		}
	} else {
		free(raw);
		return -1;
	}
	free(raw);
	return 1;
}

static int handle_admin_create(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp) {
	if (!req->body || !w2_json_validate(req->body, req->body_len)) {
		return w2_resp_error(resp, 400, "Invalid theatre entry");
	}
	char name[256] = "", type[64] = "", src[512] = "", cat_csv[256] = "", controls[2048] = "[]";
	if (w2_json_get_str(req->body, req->body_len, "name", name, sizeof(name)) != 1 || !name[0] ||
	    w2_json_get_str(req->body, req->body_len, "type", type, sizeof(type)) != 1 || !valid_type(type) ||
	    w2_json_get_str(req->body, req->body_len, "src", src, sizeof(src)) != 1 || !src[0]) {
		return w2_resp_error(resp, 400, "Missing or invalid name, type, or src");
	}
	if (parse_category_field(req->body, req->body_len, cat_csv, sizeof(cat_csv)) < 0) {
		return w2_resp_error(resp, 400, "Invalid category");
	}
	if (parse_controls_field(req->body, req->body_len, controls, sizeof(controls)) < 0) {
		return w2_resp_error(resp, 400, "Invalid controls");
	}
	int64_t plays = 0;
	(void)w2_json_get_int64(req->body, req->body_len, "plays", &plays);
	if (plays < 0) plays = 0;
	bool hidden = false;
	(void)w2_json_get_bool(req->body, req->body_len, "hidden", &hidden);

	char id[32];
	if (w2_random_hex(6, id, sizeof(id)) != 0) return w2_resp_error(resp, 500, "RNG failure");
	char plays_s[32];
	snprintf(plays_s, sizeof(plays_s), "%lld", (long long)plays);
	const char *p[8] = {id, name, type, cat_csv, src, plays_s, controls, hidden ? "true" : "false"};
	hw_app_pg_result res;
	if (w2_pg_exec(ctx,
	               "INSERT INTO theatre(id, name, type, category, src, plays, controls, hidden) "
	               "VALUES($1,$2,$3,$4,$5,$6,$7,$8) "
	               "RETURNING id, name, category, type, src, controls, plays, hidden",
	               8, p, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database insert failed");
	}
	w2_route_map dummy;
	memset(&dummy, 0, sizeof(dummy));
	w2_buf out;
	w2_buf_init(&out);
	append_public_game_full(&out, &res, 0, &dummy, true);
	w2_pg_free(&res);
	return w2_resp_json_buf(resp, 201, &out);
}

static int handle_admin_patch(const w2_ctx *ctx, const hw_app_http_req *req, const char *id, hw_app_http_resp *resp) {
	if (!valid_theatre_id(id)) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	if (!req->body || !w2_json_validate(req->body, req->body_len)) {
		return w2_resp_error(resp, 400, "Invalid theatre entry");
	}
	hw_app_pg_result cur;
	if (fetch_single_game(ctx, id, true, &cur) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable");
	}
	if (cur.row_count == 0) {
		w2_pg_free(&cur);
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	char name[256], cat_csv[256], type[64], src[512], controls[2048];
	snprintf(name, sizeof(name), "%s", w2_pg_val(&cur, 0, 1) ? w2_pg_val(&cur, 0, 1) : "");
	snprintf(cat_csv, sizeof(cat_csv), "%s", w2_pg_val(&cur, 0, 2) ? w2_pg_val(&cur, 0, 2) : "");
	snprintf(type, sizeof(type), "%s", w2_pg_val(&cur, 0, 3) ? w2_pg_val(&cur, 0, 3) : "embed");
	snprintf(src, sizeof(src), "%s", w2_pg_val(&cur, 0, 4) ? w2_pg_val(&cur, 0, 4) : "");
	snprintf(controls, sizeof(controls), "%s", w2_pg_val(&cur, 0, 5) ? w2_pg_val(&cur, 0, 5) : "[]");
	const char *plays_cur = w2_pg_val(&cur, 0, 6);
	const char *hidden_cur = w2_pg_val(&cur, 0, 7);
	int64_t plays = plays_cur ? strtoll(plays_cur, NULL, 10) : 0;
	bool hidden = hidden_cur && (hidden_cur[0] == 't' || hidden_cur[0] == '1');
	w2_pg_free(&cur);

	(void)w2_json_get_str(req->body, req->body_len, "name", name, sizeof(name));
	char new_type[64] = "";
	if (w2_json_get_str(req->body, req->body_len, "type", new_type, sizeof(new_type)) == 1) {
		if (!valid_type(new_type)) return w2_resp_error(resp, 400, "Invalid theatre type");
		snprintf(type, sizeof(type), "%s", new_type);
	}
	(void)w2_json_get_str(req->body, req->body_len, "src", src, sizeof(src));
	(void)parse_category_field(req->body, req->body_len, cat_csv, sizeof(cat_csv));
	(void)parse_controls_field(req->body, req->body_len, controls, sizeof(controls));
	(void)w2_json_get_int64(req->body, req->body_len, "plays", &plays);
	if (plays < 0) plays = 0;
	(void)w2_json_get_bool(req->body, req->body_len, "hidden", &hidden);

	char plays_s[32];
	snprintf(plays_s, sizeof(plays_s), "%lld", (long long)plays);
	const char *p[8] = {name, type, cat_csv, src, controls, plays_s, hidden ? "true" : "false", id};
	hw_app_pg_result res;
	if (w2_pg_exec(ctx,
	               "UPDATE theatre SET name=$1, type=$2, category=$3, src=$4, controls=$5, plays=$6, hidden=$7 "
	               "WHERE id=$8 RETURNING id, name, category, type, src, controls, plays, hidden",
	               8, p, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database update failed");
	}
	if (res.row_count == 0) {
		w2_pg_free(&res);
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	w2_route_map dummy;
	memset(&dummy, 0, sizeof(dummy));
	w2_buf out;
	w2_buf_init(&out);
	append_public_game_full(&out, &res, 0, &dummy, true);
	w2_pg_free(&res);
	return w2_resp_json_buf(resp, 200, &out);
}

static int handle_admin_delete(const w2_ctx *ctx, const char *id, hw_app_http_resp *resp) {
	if (!valid_theatre_id(id)) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	const char *p[1] = {id};
	hw_app_pg_result res;
	if (w2_pg_exec(ctx, "DELETE FROM theatre WHERE id = $1 RETURNING id", 1, p, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database delete failed");
	}
	bool deleted = (res.row_count > 0);
	w2_pg_free(&res);
	if (!deleted) {
		w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0);
		return 1;
	}
	return w2_resp_json(resp, 200, "{}");
}

static int handle_admin_export(const w2_ctx *ctx, hw_app_http_resp *resp) {
	hw_app_pg_result res;
	if (w2_pg_exec(ctx,
	               "SELECT id, name, category, type, src, controls, plays, hidden FROM theatre ORDER BY \"index\"",
	               0, NULL, &res) != 0) {
		return w2_resp_error(resp, 502, "Theatre database unavailable");
	}
	w2_route_map dummy;
	memset(&dummy, 0, sizeof(dummy));
	w2_buf out;
	w2_buf_init(&out);
	w2_buf_append_char(&out, '[');
	for (size_t r = 0; r < res.row_count; r++) {
		if (r > 0) w2_buf_append_char(&out, ',');
		append_public_game_full(&out, &res, r, &dummy, true);
	}
	w2_buf_append_char(&out, ']');
	w2_pg_free(&res);
	(void)w2_resp_add_header(resp, "Content-Disposition: attachment; filename=\"theatre.json\"");
	return w2_resp_json_buf(resp, 200, &out);
}

static int handle_admin_import(const w2_ctx *ctx, const hw_app_http_req *req, hw_app_http_resp *resp) {
	if (!req->body || !w2_json_validate(req->body, req->body_len)) {
		return w2_resp_error(resp, 400, "Expected a JSON array of entries.");
	}
	const char *arr_start = (const char *)req->body;
	while (*arr_start == ' ' || *arr_start == '\t' || *arr_start == '\r' || *arr_start == '\n') arr_start++;
	bool prune = false;
	char *arr_buf = NULL;
	const char *entries_ptr = arr_start;
	size_t entries_len = req->body_len - (size_t)(arr_start - (const char *)req->body);

	if (*arr_start == '{') {
		(void)w2_json_get_bool(req->body, req->body_len, "prune", &prune);
		arr_buf = malloc(req->body_len + 1);
		if (!arr_buf) return w2_resp_error(resp, 500, "Out of memory");
		if (w2_json_get_raw(req->body, req->body_len, "entries", arr_buf, req->body_len + 1) != 1 ||
		    arr_buf[0] != '[') {
			free(arr_buf);
			return w2_resp_error(resp, 400, "Expected a JSON array of entries.");
		}
		entries_ptr = arr_buf;
		entries_len = strlen(arr_buf);
	} else if (*arr_start != '[') {
		return w2_resp_error(resp, 400, "Expected a JSON array of entries.");
	}

	/* Iterate top-level objects in the JSON array. */
	int imported = 0;
	w2_buf kept_ids_arr;
	w2_buf_init(&kept_ids_arr);
	w2_buf_append_char(&kept_ids_arr, '{');

	const char *p = entries_ptr + 1;
	const char *end = entries_ptr + entries_len;
	while (p < end) {
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
		if (p >= end || *p == ']') break;
		if (*p != '{') {
			w2_buf_free(&kept_ids_arr);
			free(arr_buf);
			return w2_resp_error(resp, 400, "Invalid import data");
		}
		const char *obj_start = p;
		int depth = 0;
		bool in_str = false;
		while (p < end) {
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
		char id[64] = "", name[256] = "", type[64] = "embed", src[512] = "", cat_csv[256] = "", controls[2048] = "[]";
		if (w2_json_get_str((const uint8_t *)obj_start, obj_len, "id", id, sizeof(id)) != 1 || !valid_theatre_id(id)) {
			(void)w2_random_hex(6, id, sizeof(id));
		}
		(void)w2_json_get_str((const uint8_t *)obj_start, obj_len, "name", name, sizeof(name));
		(void)w2_json_get_str((const uint8_t *)obj_start, obj_len, "type", type, sizeof(type));
		if (!valid_type(type)) {
			w2_buf_free(&kept_ids_arr);
			free(arr_buf);
			return w2_resp_error(resp, 400, "Invalid entry type in import");
		}
		(void)w2_json_get_str((const uint8_t *)obj_start, obj_len, "src", src, sizeof(src));
		(void)parse_category_field((const uint8_t *)obj_start, obj_len, cat_csv, sizeof(cat_csv));
		(void)parse_controls_field((const uint8_t *)obj_start, obj_len, controls, sizeof(controls));
		int64_t plays = 0;
		(void)w2_json_get_int64((const uint8_t *)obj_start, obj_len, "plays", &plays);
		if (plays < 0) plays = 0;
		bool hidden = false;
		(void)w2_json_get_bool((const uint8_t *)obj_start, obj_len, "hidden", &hidden);

		char plays_s[32];
		snprintf(plays_s, sizeof(plays_s), "%lld", (long long)plays);
		const char *up[8] = {name, type, cat_csv, src, plays_s, controls, hidden ? "true" : "false", id};
		hw_app_pg_result ures;
		if (w2_pg_exec(ctx,
		               "UPDATE theatre SET name=$1, type=$2, category=$3, src=$4, plays=$5, controls=$6, hidden=$7 "
		               "WHERE id=$8 RETURNING id",
		               8, up, &ures) != 0) {
			w2_buf_free(&kept_ids_arr);
			free(arr_buf);
			return w2_resp_error(resp, 502, "Database import error");
		}
		bool updated = (ures.row_count > 0);
		w2_pg_free(&ures);
		if (!updated) {
			const char *ip[8] = {id, name, type, cat_csv, src, plays_s, controls, hidden ? "true" : "false"};
			hw_app_pg_result ires;
			if (w2_pg_exec(ctx,
			               "INSERT INTO theatre(id, name, type, category, src, plays, controls, hidden) "
			               "VALUES($1,$2,$3,$4,$5,$6,$7,$8)",
			               8, ip, &ires) != 0) {
				w2_buf_free(&kept_ids_arr);
				free(arr_buf);
				return w2_resp_error(resp, 502, "Database insert error");
			}
			w2_pg_free(&ires);
		}
		if (imported > 0) w2_buf_append_char(&kept_ids_arr, ',');
		w2_buf_appendf(&kept_ids_arr, "\"%s\"", id);
		imported++;
	}
	w2_buf_append_char(&kept_ids_arr, '}');
	free(arr_buf);

	int pruned = 0;
	if (prune) {
		hw_app_pg_result pres;
		if (imported == 0) {
			if (w2_pg_exec(ctx, "DELETE FROM theatre RETURNING id", 0, NULL, &pres) == 0) {
				pruned = (int)pres.row_count;
				w2_pg_free(&pres);
			}
		} else {
			const char *pp[1] = {kept_ids_arr.data ? kept_ids_arr.data : "{}"};
			if (w2_pg_exec(ctx, "DELETE FROM theatre WHERE NOT (id = ANY($1)) RETURNING id", 1, pp, &pres) == 0) {
				pruned = (int)pres.row_count;
				w2_pg_free(&pres);
			}
		}
	}
	w2_buf_free(&kept_ids_arr);

	char out[128];
	snprintf(out, sizeof(out), "{\"imported\":%d,\"pruned\":%d}", imported, pruned);
	return w2_resp_json(resp, 200, out);
}

static bool valid_thumb_id(const char *id) {
	if (!id || !*id || strlen(id) > 64) return false;
	for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) return false;
	}
	return true;
}

static int handle_admin_thumbnail(const w2_ctx *ctx, const hw_app_http_req *req, const char *id, hw_app_http_resp *resp) {
	if (!ctx->cfg.theatre_dir[0]) {
		return w2_resp_error(resp, 400, "Theatre files are not hosted locally.");
	}
	if (!valid_thumb_id(id)) {
		return w2_resp_error(resp, 400, "Invalid theatre entry id.");
	}
	char thumb_dir[W2_MAX_PATH], thumb_path[W2_MAX_PATH];
	snprintf(thumb_dir, sizeof(thumb_dir), "%.2048s/thumbnails", ctx->cfg.theatre_dir);
	snprintf(thumb_path, sizeof(thumb_path), "%.2500s/%.64s.webp", thumb_dir, id);

	if (strcmp(req->method, "DELETE") == 0) {
		if (unlink(thumb_path) != 0 && errno != ENOENT) {
			return w2_resp_error(resp, 500, "Unable to remove the thumbnail.");
		}
		return w2_resp_json(resp, 200, "{\"ok\":true}");
	}
	if (strcmp(req->method, "PUT") != 0) {
		return w2_resp_error(resp, 405, "Method not allowed");
	}
	hw_app_pg_result cur;
	if (fetch_single_game(ctx, id, true, &cur) != 0 || cur.row_count == 0) {
		w2_pg_free(&cur);
		return w2_resp_error(resp, 404, "Theatre entry not found.");
	}
	w2_pg_free(&cur);

	if (!req->body || req->body_len == 0) {
		return w2_resp_error(resp, 400, "No thumbnail uploaded.");
	}
	if (req->body_len > 5U * 1024U * 1024U) {
		return w2_resp_error(resp, 400, "Thumbnail must be 5 MB or smaller.");
	}

	const uint8_t *payload = req->body;
	size_t plen = req->body_len;
	const char *ctype = w2_req_header(req, "Content-Type");
	if (ctype && strstr(ctype, "multipart/form-data")) {
		const char *bpos = strstr(ctype, "boundary=");
		if (!bpos) return w2_resp_error(resp, 400, "No thumbnail uploaded.");
		bpos += 9;
		char boundary[128];
		size_t bl = 0;
		if (*bpos == '"') {
			bpos++;
			while (*bpos && *bpos != '"' && bl + 1 < sizeof(boundary)) boundary[bl++] = *bpos++;
		} else {
			while (*bpos && *bpos != ';' && *bpos != ' ' && bl + 1 < sizeof(boundary)) boundary[bl++] = *bpos++;
		}
		boundary[bl] = '\0';
		const char *hdr_end = NULL;
		for (size_t i = 0; i + 4 <= plen; i++) {
			if (memcmp(payload + i, "\r\n\r\n", 4) == 0) {
				hdr_end = (const char *)(payload + i);
				break;
			}
		}
		if (!hdr_end) return w2_resp_error(resp, 400, "No thumbnail uploaded.");
		if (!strstr((const char *)payload, "image/webp")) {
			return w2_resp_error(resp, 400, "Thumbnail must be a webp image.");
		}
		const uint8_t *start = (const uint8_t *)(hdr_end + 4);
		const uint8_t *end = payload + plen;
		for (const uint8_t *q = start; q + bl <= end; q++) {
			if (memcmp(q, boundary, bl) == 0) {
				end = q;
				if (end >= start + 2 && end[-2] == '-' && end[-1] == '-') end -= 2;
				if (end >= start + 2 && end[-2] == '\r' && end[-1] == '\n') end -= 2;
				break;
			}
		}
		payload = start;
		plen = (size_t)(end - start);
	}
	if (plen < 12 || memcmp(payload, "RIFF", 4) != 0 || memcmp(payload + 8, "WEBP", 4) != 0) {
		return w2_resp_error(resp, 400, "Thumbnail must be a webp image.");
	}

	(void)mkdir(thumb_dir, 0755);
	int fd = open(thumb_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return w2_resp_error(resp, 500, "Unable to save the thumbnail.");
	size_t off = 0;
	while (off < plen) {
		ssize_t w = write(fd, payload + off, plen - off);
		if (w <= 0) {
			close(fd);
			return w2_resp_error(resp, 500, "Unable to save the thumbnail.");
		}
		off += (size_t)w;
	}
	close(fd);
	return w2_resp_json(resp, 200, "{\"ok\":true}");
}

/* ---- Shared SSR helpers for routes_site.c ---------------------------------------------------- */

int w2_theatre_count_public(const w2_ctx *ctx, int64_t *total_out) {
	if (!ctx || !total_out) return -1;
	*total_out = 0;
	hw_app_pg_result res;
	if (w2_pg_exec(ctx, "SELECT COUNT(*) FROM theatre WHERE NOT hidden", 0, NULL, &res) != 0) {
		return -1;
	}
	if (res.row_count > 0) {
		const char *v = w2_pg_val(&res, 0, 0);
		if (v) *total_out = strtoll(v, NULL, 10);
	}
	w2_pg_free(&res);
	return 0;
}

int w2_theatre_query_public(const w2_ctx *ctx, const char *q, const char *category, const char *sort,
                            const char *order, int limit, int offset, hw_app_pg_result *res_out) {
	if (!ctx || !res_out) return -1;
	hu_list_opts opts;
	memset(&opts, 0, sizeof(opts));
	if (q && *q) {
		opts.has_q = true;
		snprintf(opts.q, sizeof(opts.q), "%s", q);
	}
	if (category && *category) {
		opts.category_count = 1;
		snprintf(opts.category[0], sizeof(opts.category[0]), "%s", category);
	}
	snprintf(opts.sort, sizeof(opts.sort), "%s", (sort && *sort) ? sort : (opts.has_q ? "relevance" : "plays"));
	snprintf(opts.order, sizeof(opts.order), "%s", (order && *order) ? order : "desc");
	if (limit > 0) {
		opts.has_limit = true;
		opts.limit = limit;
	}
	if (offset > 0) {
		opts.has_offset = true;
		opts.offset = offset;
	}
	return run_theatre_list_query(ctx, &opts, res_out);
}

int w2_theatre_fetch_game(const w2_ctx *ctx, const char *id, const w2_route_map *routes, w2_buf *json_out,
                          char *name_out, size_t name_cap, char *controls_out, size_t controls_cap) {
	if (!ctx || !id || !routes || !json_out) return -1;
	if (!valid_theatre_id(id)) return 0;
	hw_app_pg_result res;
	if (fetch_single_game(ctx, id, false, &res) != 0) {
		return -1;
	}
	if (res.row_count == 0) {
		w2_pg_free(&res);
		return 0;
	}
	if (name_out && name_cap > 0) {
		const char *nm = w2_pg_val(&res, 0, 1);
		snprintf(name_out, name_cap, "%s", nm ? nm : "");
	}
	if (controls_out && controls_cap > 0) {
		const char *ctrl = w2_pg_val(&res, 0, 5);
		snprintf(controls_out, controls_cap, "%s", (ctrl && *ctrl) ? ctrl : "[]");
	}
	append_public_game_full(json_out, &res, 0, routes, false);
	w2_pg_free(&res);
	return 1;
}

/* ---- Route dispatcher ------------------------------------------------------------------------ */

int w2_route_theatre(w2_ctx *ctx, const hw_app_http_req *req, const char *path,
                     const w2_route_map *routes, hw_app_http_resp *resp) {
	const char *m = req->method ? req->method : "GET";
	bool is_get_head = (strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0);

	// Public /v1/games/*
	if (strcmp(path, "/v1/games") == 0 || strcmp(path, "/v1/games/") == 0) {
		if (strcmp(m, "OPTIONS") == 0) {
			w2_resp_apply_cors(ctx, resp);
			return w2_resp_set_bytes(resp, 204, "text/plain; charset=utf-8", "", 0), 1;
		}
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		w2_user u;
		bool is_admin = w2_resolve_user(ctx, req, &u) && u.admin && !u.banned;
		hu_list_opts opts;
		char err[256];
		if (!parse_hu_list_query(req->query, is_admin, &opts, err, sizeof(err))) {
			w2_resp_apply_cors(ctx, resp);
			return w2_resp_error(resp, 400, err), 1;
		}
		return handle_list_response(ctx, &opts, routes, resp, true), 1;
	}

	if (strncmp(path, "/v1/games/", 10) == 0) {
		if (strcmp(m, "OPTIONS") == 0) {
			w2_resp_apply_cors(ctx, resp);
			return w2_resp_set_bytes(resp, 204, "text/plain; charset=utf-8", "", 0), 1;
		}
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		const char *rest = path + 10;
		char id[128];
		size_t rlen = strlen(rest);
		if (rlen > 0 && rest[rlen - 1] == '/') rlen--;
		if (rlen == 0 || rlen >= sizeof(id)) {
			w2_resp_apply_cors(ctx, resp);
			return w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0), 1;
		}
		memcpy(id, rest, rlen);
		id[rlen] = '\0';
		return handle_show_game(ctx, id, routes, resp, true, false), 1;
	}

	// Internal /v2/* and HU opaque query/game/play/player endpoints
	if (strcmp(path, "/v2/query") == 0 || strcmp(path, routes->query_path) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		w2_user u;
		bool is_admin = w2_resolve_user(ctx, req, &u) && u.admin && !u.banned;
		hu_list_opts opts;
		char err[256];
		if (!parse_hu_list_query(req->query, is_admin, &opts, err, sizeof(err))) {
			return w2_resp_error(resp, 400, err), 1;
		}
		return handle_list_response(ctx, &opts, routes, resp, false), 1;
	}

	if (strcmp(path, "/v2/game") == 0 || strcmp(path, routes->game_path) == 0) {
		if (strcmp(m, "POST") != 0) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		char id[128] = "";
		if (!req->body || w2_json_get_str(req->body, req->body_len, "id", id, sizeof(id)) != 1 || !id[0]) {
			return w2_resp_error(resp, 400, "Missing game id"), 1;
		}
		return handle_show_game(ctx, id, routes, resp, false, false), 1;
	}

	if (strcmp(path, "/v2/play") == 0 || strcmp(path, routes->play_path) == 0) {
		if (strcmp(m, "POST") != 0) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		char id[128] = "";
		if (!req->body || w2_json_get_str(req->body, req->body_len, "id", id, sizeof(id)) != 1 || !id[0]) {
			return w2_resp_error(resp, 400, "Missing game id"), 1;
		}
		return handle_count_play(ctx, id, resp), 1;
	}

	if (strcmp(path, routes->player_path) == 0) {
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		return handle_hu_player(ctx, req, routes, resp), 1;
	}

	// Admin & Theatre CRUD /api/theatre/*
	if (strcmp(path, "/api/theatre") == 0 || strcmp(path, "/api/theatre/") == 0) {
		w2_user admin;
		if (!w2_require_theatre_admin(ctx, req, resp, &admin)) return 1;
		if (is_get_head) {
			hu_list_opts opts;
			char err[256];
			if (!parse_hu_list_query(req->query, admin.admin, &opts, err, sizeof(err))) {
				return w2_resp_error(resp, 400, err), 1;
			}
			return handle_list_response(ctx, &opts, routes, resp, false), 1;
		}
		if (strcmp(m, "POST") == 0) return handle_admin_create(ctx, req, resp), 1;
		return w2_resp_error(resp, 405, "Method not allowed"), 1;
	}

	if (strcmp(path, "/api/theatre/export") == 0) {
		if (!w2_require_theatre_admin(ctx, req, resp, NULL)) return 1;
		if (!is_get_head) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		return handle_admin_export(ctx, resp), 1;
	}

	if (strcmp(path, "/api/theatre/import") == 0) {
		if (!w2_require_theatre_admin(ctx, req, resp, NULL)) return 1;
		if (strcmp(m, "POST") != 0) return w2_resp_error(resp, 405, "Method not allowed"), 1;
		return handle_admin_import(ctx, req, resp), 1;
	}

	if (strncmp(path, "/api/theatre/", 13) == 0) {
		const char *rest = path + 13;
		const char *slash = strchr(rest, '/');
		char id[128];
		size_t idlen = slash ? (size_t)(slash - rest) : strlen(rest);
		if (idlen == 0 || idlen >= sizeof(id)) {
			return w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0), 1;
		}
		memcpy(id, rest, idlen);
		id[idlen] = '\0';

		if (slash && strcmp(slash, "/plays") == 0) {
			if (strcmp(m, "PUT") != 0) return w2_resp_error(resp, 405, "Method not allowed"), 1;
			return handle_count_play(ctx, id, resp), 1;
		}
		if (slash && strcmp(slash, "/thumbnail") == 0) {
			if (!w2_require_theatre_admin(ctx, req, resp, NULL)) return 1;
			return handle_admin_thumbnail(ctx, req, id, resp), 1;
		}
		if (!slash || strcmp(slash, "/") == 0) {
			if (!w2_require_theatre_admin(ctx, req, resp, NULL)) return 1;
			if (is_get_head) return handle_show_game(ctx, id, routes, resp, false, true), 1;
			if (strcmp(m, "PATCH") == 0) return handle_admin_patch(ctx, req, id, resp), 1;
			if (strcmp(m, "DELETE") == 0) return handle_admin_delete(ctx, id, resp), 1;
			return w2_resp_error(resp, 405, "Method not allowed"), 1;
		}
		return w2_resp_set_bytes(resp, 404, "application/json; charset=utf-8", "", 0), 1;
	}

	return 0;
}
