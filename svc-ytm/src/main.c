#include "yt_botguard.h"
#include "yt_remux.h"
#include "yt_ytm.h"
#include "vey_fw_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct svc_ytm_ctx {
    yt_http_ctx *http;
    yt_solver   *solver;
    char        *cookie_header;
} svc_ytm_ctx;

static void handle_health(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    (void)req; (void)ctx;
    fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-ytm\",\"version\":\"0.5.0\"}");
}

static void handle_match(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    char *q = fw_http_srv_req_query_param(req, "q");
    if (!q || !q[0]) {
        free(q);
        fw_http_srv_resp_set_error(resp, 400, "missing 'q' query parameter");
        return;
    }
    yt_song_list songs;
    char err[256] = { 0 };
    fw_status st = yt_ytm_search_songs(ctx->http, q, 24, &songs, err, sizeof(err));
    free(q);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 500, err[0] ? err : "match search failed");
        return;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < songs.count; i++) {
        const yt_song *s = &songs.items[i];
        if (s->kind && strcmp(s->kind, "song") != 0 && strcmp(s->kind, "video") != 0) continue;
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "videoId", s->video_id ? s->video_id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", s->title ? s->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", s->artist ? s->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", s->album ? s->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", s->thumbnail_url ? s->thumbnail_url : "");
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", s->duration_secs);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    yt_song_list_free(&songs);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static void handle_browse(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    char *id = fw_http_srv_req_query_param(req, "id");
    char *radio = fw_http_srv_req_query_param(req, "radio");
    char *v = fw_http_srv_req_query_param(req, "v");

    yt_auth auth = yt_auth_get(ctx->http);
    char *body = NULL;
    const char *endpoint = "browse";
    if (radio && v) {
        endpoint = "next";
        body = yt_innertube_body("WEB_REMIX", YT_REMIX_VERSION, auth.visitor, NULL, NULL, NULL);
    } else {
        body = yt_innertube_body("WEB_REMIX", YT_REMIX_VERSION, auth.visitor, NULL, NULL, NULL);
    }
    free(id); free(radio); free(v);

    yyjson_doc *doc = NULL;
    char err[256] = { 0 };
    fw_status st = yt_innertube_post(ctx->http, endpoint, body ? body : "{}", auth.api_key,
                                     "WEB_REMIX", YT_REMIX_VERSION, auth.visitor, NULL,
                                     &doc, err, sizeof(err));
    free(body);
    yt_auth_free(&auth);
    if (st != FW_OK || !doc) {
        fw_http_srv_resp_set_error(resp, 502, err[0] ? err : "browse endpoint failed");
        return;
    }
    yt_browse_item_list items = yt_parse_ytm_browse_response(yyjson_doc_get_root(doc), 40);
    yyjson_doc_free(doc);

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < items.count; i++) {
        const yt_browse_item *it = &items.items[i];
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "videoId", it->video_id ? it->video_id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", it->title ? it->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", it->artist ? it->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", it->album ? it->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", it->thumbnail_url ? it->thumbnail_url : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "category", it->category ? it->category : "");
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", it->duration_secs);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    yt_browse_item_list_free(&items);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static void handle_search(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    char *q = fw_http_srv_req_query_param(req, "q");
    if (!q || !q[0]) {
        free(q);
        fw_http_srv_resp_set_error(resp, 400, "missing 'q' query parameter");
        return;
    }
    char *limit_s = fw_http_srv_req_query_param(req, "limit");
    size_t limit = limit_s ? (size_t)atoi(limit_s) : 20;
    free(limit_s);

    yt_song_list songs;
    char err[256] = { 0 };
    fw_status st = yt_ytm_search_songs(ctx->http, q, limit, &songs, err, sizeof(err));
    free(q);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 500, err[0] ? err : "search failed");
        return;
    }

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < songs.count; i++) {
        const yt_song *s = &songs.items[i];
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "videoId", s->video_id ? s->video_id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", s->title ? s->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", s->artist ? s->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", s->album ? s->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", s->thumbnail_url ? s->thumbnail_url : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "clipUrl", s->clip_url ? s->clip_url : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "clipVideoId", s->clip_video_id ? s->clip_video_id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "kind", s->kind ? s->kind : "");
        yyjson_mut_obj_add_bool(mdoc, item, "hasVideo", s->has_video);
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", s->duration_secs);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    yt_song_list_free(&songs);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static void handle_audio(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    /* Path: /api/audio/:id or /api/audio?id=... */
    const char *vid = NULL;
    char *allocated_id = NULL;
    if (strncmp(req->path, "/api/audio/", 11) == 0) {
        vid = req->path + 11;
    } else {
        allocated_id = fw_http_srv_req_query_param(req, "id");
        vid = allocated_id;
    }
    if (!vid || !yt_valid_video_id(vid)) {
        free(allocated_id);
        fw_http_srv_resp_set_error(resp, 400, "invalid or missing video id");
        return;
    }

    yt_extract_result extract;
    char err[512] = { 0 };
    fw_status st = yt_sabr_extract_audio_full(ctx->http, ctx->solver, vid,
                                             ctx->cookie_header, NULL, NULL,
                                             &extract, err, sizeof(err));
    free(allocated_id);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 502, err[0] ? err : "audio extraction failed");
        return;
    }

    /* Remux to Ogg Opus */
    yt_remux_result remux;
    st = yt_remux_webm_to_ogg(extract.webm.data, extract.webm.len, &remux, err, sizeof(err));
    yt_extract_result_free(&extract);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 502, err[0] ? err : "remux to ogg failed");
        return;
    }

    resp->status_code = 200;
    resp->content_type = "audio/ogg; codecs=opus";
    fw_buf_append(&resp->body, remux.ogg.data, remux.ogg.len);
    yt_remux_result_free(&remux);
}

static void handle_video(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_ytm_ctx *ctx) {
    /* POST /api/video with {"videoId":"...", "maxHeight":480} */
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing request body");
        return;
    }
    yyjson_doc *doc = yyjson_read(req->body, req->body_len, 0);
    if (!doc) {
        fw_http_srv_resp_set_error(resp, 400, "invalid json");
        return;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *vid = fw_json_str(root, "videoId");
    if (!vid) vid = fw_json_str(root, "id");
    uint64_t max_height = 480;
    fw_json_u64(root, "maxHeight", &max_height);
    if (!vid || !yt_valid_video_id(vid)) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "invalid videoId");
        return;
    }

    yt_extract_result extract;
    char err[512] = { 0 };
    fw_status st = yt_sabr_extract_video_full(ctx->http, ctx->solver, vid,
                                             ctx->cookie_header, (uint32_t)max_height,
                                             NULL, NULL, &extract, err, sizeof(err));
    yyjson_doc_free(doc);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 502, err[0] ? err : "video extraction failed");
        return;
    }

    resp->status_code = 200;
    resp->content_type = "video/mp4";
    fw_buf_append(&resp->body, extract.webm.data, extract.webm.len);
    yt_extract_result_free(&extract);
}

static void ytm_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    svc_ytm_ctx *ctx = (svc_ytm_ctx *)user;
    if (strcmp(req->method, "OPTIONS") == 0) {
        resp->status_code = 204;
        return;
    }
    if (strcmp(req->path, "/health") == 0 || strcmp(req->path, "/api/health") == 0) {
        handle_health(req, resp, ctx);
    } else if (strcmp(req->path, "/api/search") == 0) {
        handle_search(req, resp, ctx);
    } else if (strcmp(req->path, "/api/match") == 0) {
        handle_match(req, resp, ctx);
    } else if (strcmp(req->path, "/api/browse") == 0 || strcmp(req->path, "/api/home") == 0) {
        handle_browse(req, resp, ctx);
    } else if (strncmp(req->path, "/api/audio", 10) == 0) {
        handle_audio(req, resp, ctx);
    } else if (strcmp(req->path, "/api/video") == 0 && strcmp(req->method, "POST") == 0) {
        handle_video(req, resp, ctx);
    } else {
        fw_http_srv_resp_set_error(resp, 404, "not found");
    }
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size < 0) { fclose(f); return NULL; }
    rewind(f);
    char *data = (char *)malloc((size_t)size + 1);
    if (!data) { fclose(f); return NULL; }
    size_t got = fread(data, 1, (size_t)size, f);
    fclose(f);
    data[got] = '\0';
    return data;
}

int main(int argc, char **argv) {
    uint16_t port = 4175;
    const char *solver_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--solver-lib") == 0 && i + 1 < argc) {
            solver_path = argv[++i];
        }
    }
    svc_ytm_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.http = yt_http_ctx_create();
    if (!ctx.http) {
        fprintf(stderr, "svc-ytm: failed to initialize HTTP context\n");
        return 1;
    }
    if (!solver_path) {
        solver_path = "vey/third-party/yt-rust/assets/yt_solver_lib.min.js";
    }
    char *solver_lib_js = read_file(solver_path);
    if (solver_lib_js) {
        yt_solver_config cfg = { solver_lib_js, 0, 0 };
        ctx.solver = yt_solver_create(&cfg);
        free(solver_lib_js);
    }
    if (!ctx.solver) {
        fprintf(stderr, "svc-ytm: warning: solver not initialized (audio/video will require solver)\n");
    }

    fw_http_server *srv = fw_http_server_create("127.0.0.1", port, ytm_router, &ctx);
    if (!srv) {
        fprintf(stderr, "svc-ytm: failed to bind 127.0.0.1:%u\n", (unsigned)port);
        yt_http_ctx_destroy(ctx.http);
        if (ctx.solver) yt_solver_destroy(ctx.solver);
        return 1;
    }
    if (fw_http_server_start(srv) != FW_OK) {
        fprintf(stderr, "svc-ytm: failed to start server\n");
        fw_http_server_destroy(srv);
        yt_http_ctx_destroy(ctx.http);
        if (ctx.solver) yt_solver_destroy(ctx.solver);
        return 1;
    }
    printf("svc-ytm listening on http://127.0.0.1:%u\n", (unsigned)fw_http_server_port(srv));
    fflush(stdout);

    char line[64];
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "quit", 4) == 0 || strncmp(line, "exit", 4) == 0) break;
    }

    fw_http_server_stop(srv);
    fw_http_server_destroy(srv);
    yt_http_ctx_destroy(ctx.http);
    if (ctx.solver) yt_solver_destroy(ctx.solver);
    free(ctx.cookie_header);
    return 0;
}
