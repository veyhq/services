#include "lrc_pipeline.h"
#include "vey_fw_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct svc_lyrics_ctx {
    lrc_http_ctx *http;
} svc_lyrics_ctx;

static void handle_health(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    (void)req; (void)ctx;
    fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-lyrics\",\"version\":\"0.5.0\"}");
}

static void handle_providers(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    (void)req; (void)ctx;
    char *cat = lrc_provider_catalog_json();
    fw_http_srv_resp_set_json(resp, 200, cat ? cat : "[]");
    free(cat);
}

static void handle_validate(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    (void)ctx;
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
    const char *ref_text = fw_json_str(root, "reference");
    if (!ref_text) ref_text = fw_json_str(root, "ref");
    const char *cand_text = fw_json_str(root, "candidate");
    if (!cand_text) cand_text = fw_json_str(root, "cand");
    if (!ref_text || !cand_text) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "expected 'reference' and 'candidate' strings");
        return;
    }
    lrc_validation_result vr;
    fw_status st = lrc_validate_lyrics_candidate(ref_text, strlen(ref_text), cand_text, strlen(cand_text), &vr);
    yyjson_doc_free(doc);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 500, "validation failed");
        return;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *mroot = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, mroot);
    yyjson_mut_obj_add_strcpy(mdoc, mroot, "normalizedReference", vr.normalized_reference ? vr.normalized_reference : "");
    yyjson_mut_obj_add_strcpy(mdoc, mroot, "normalizedCandidate", vr.normalized_candidate ? vr.normalized_candidate : "");
    yyjson_mut_obj_add_real(mdoc, mroot, "wordAccuracy", vr.word_accuracy);
    yyjson_mut_obj_add_real(mdoc, mroot, "sequenceSimilarity", vr.sequence_similarity);
    yyjson_mut_obj_add_bool(mdoc, mroot, "accepted", vr.accepted);
    yyjson_mut_obj_add_strcpy(mdoc, mroot, "grade", lrc_grade_str(vr.grade));

    yyjson_mut_val *mw = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < vr.missing_count; i++) yyjson_mut_arr_add_strcpy(mdoc, mw, vr.missing_words[i]);
    yyjson_mut_obj_add_val(mdoc, mroot, "missingWords", mw);

    yyjson_mut_val *ew = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < vr.extra_count; i++) yyjson_mut_arr_add_strcpy(mdoc, ew, vr.extra_words[i]);
    yyjson_mut_obj_add_val(mdoc, mroot, "extraWords", ew);

    char *json_out = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    lrc_validation_result_free(&vr);
    fw_http_srv_resp_set_json(resp, 200, json_out ? json_out : "{}");
    free(json_out);
}

static void handle_enrich(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing request body");
        return;
    }
    lrc_query q = { 0 };
    if (lrc_query_from_json(req->body, req->body_len, &q) != FW_OK) {
        fw_http_srv_resp_set_error(resp, 400, "invalid query json");
        return;
    }
    lrc_track_meta meta = { 0 };
    char err[256] = { 0 };
    fw_status st = lrc_resolve_query_context(ctx->http, &q, &meta, err, sizeof(err));
    if (st != FW_OK) {
        lrc_query_free(&q);
        lrc_track_meta_free(&meta);
        fw_http_srv_resp_set_error(resp, 400, err[0] ? err : "enrich failed");
        return;
    }
    lrc_alt_list empty = { 0 };
    lrc_response full_resp;
    lrc_finalize_response(&q, &meta, &empty, NULL, 0, &full_resp);
    char *resp_json = lrc_response_to_json(&full_resp, false);
    lrc_response_free(&full_resp);
    lrc_query_free(&q);
    lrc_track_meta_free(&meta);
    fw_http_srv_resp_set_json(resp, 200, resp_json ? resp_json : "{}");
    free(resp_json);
}

static void handle_lyrics(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing request body");
        return;
    }
    lrc_query q = { 0 };
    if (lrc_query_from_json(req->body, req->body_len, &q) != FW_OK) {
        fw_http_srv_resp_set_error(resp, 400, "invalid query json");
        return;
    }
    lrc_response out;
    char err[256] = { 0 };
    fw_status st = lrc_resolve_lyrics_streaming(ctx->http, &q, NULL, NULL, &out, err, sizeof(err));
    lrc_query_free(&q);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 400, err[0] ? err : "resolve lyrics failed");
        return;
    }
    char *resp_json = lrc_response_to_json(&out, false);
    lrc_response_free(&out);
    fw_http_srv_resp_set_json(resp, 200, resp_json ? resp_json : "{}");
    free(resp_json);
}

static void handle_compare(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_lyrics_ctx *ctx) {
    char *ids_param = fw_http_srv_req_query_param(req, "ids");
    char *album = fw_http_srv_req_query_param(req, "album");
    if (!ids_param) {
        free(album);
        fw_http_srv_resp_set_error(resp, 400, "missing 'ids' query parameter (comma-separated video ids)");
        return;
    }
    const char *id_ptrs[16];
    size_t id_count = 0;
    char *p = ids_param;
    while (*p && id_count < 16) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        char *t = fw_trim_inplace(p);
        if (t[0]) id_ptrs[id_count++] = t;
        if (!comma) break;
        p = comma + 1;
    }
    lrc_url_comparison cmp;
    fw_status st = lrc_compare_youtube_music_urls(ctx->http, id_ptrs, id_count, album, NULL, NULL, &cmp);
    free(ids_param);
    free(album);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 500, "compare failed");
        return;
    }
    char *out_json = lrc_url_comparison_to_json(&cmp, false);
    lrc_url_comparison_free(&cmp);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "{}");
    free(out_json);
}

static void lyrics_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    svc_lyrics_ctx *ctx = (svc_lyrics_ctx *)user;
    if (strcmp(req->method, "OPTIONS") == 0) {
        resp->status_code = 204;
        return;
    }
    if (strcmp(req->path, "/health") == 0 || strcmp(req->path, "/api/health") == 0) {
        handle_health(req, resp, ctx);
    } else if (strcmp(req->path, "/api/lyrics/providers") == 0) {
        handle_providers(req, resp, ctx);
    } else if (strcmp(req->path, "/api/lyrics/validate") == 0 && strcmp(req->method, "POST") == 0) {
        handle_validate(req, resp, ctx);
    } else if (strcmp(req->path, "/api/lyrics/enrich") == 0 && strcmp(req->method, "POST") == 0) {
        handle_enrich(req, resp, ctx);
    } else if (strcmp(req->path, "/api/lyrics") == 0 && strcmp(req->method, "POST") == 0) {
        handle_lyrics(req, resp, ctx);
    } else if (strcmp(req->path, "/api/lyrics/compare") == 0) {
        handle_compare(req, resp, ctx);
    } else {
        fw_http_srv_resp_set_error(resp, 404, "not found");
    }
}

int main(int argc, char **argv) {
    uint16_t port = 4174;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = (uint16_t)atoi(argv[++i]);
        }
    }
    svc_lyrics_ctx ctx;
    ctx.http = lrc_http_ctx_create();
    if (!ctx.http) {
        fprintf(stderr, "svc-lyrics: failed to initialize HTTP clients\n");
        return 1;
    }
    fw_http_server *srv = fw_http_server_create("127.0.0.1", port, lyrics_router, &ctx);
    if (!srv) {
        fprintf(stderr, "svc-lyrics: failed to bind 127.0.0.1:%u\n", (unsigned)port);
        lrc_http_ctx_destroy(ctx.http);
        return 1;
    }
    if (fw_http_server_start(srv) != FW_OK) {
        fprintf(stderr, "svc-lyrics: failed to start server\n");
        fw_http_server_destroy(srv);
        lrc_http_ctx_destroy(ctx.http);
        return 1;
    }
    printf("svc-lyrics listening on http://127.0.0.1:%u\n", (unsigned)fw_http_server_port(srv));
    fflush(stdout);

    /* Run until stdin closed or process interrupted */
    char line[64];
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "quit", 4) == 0 || strncmp(line, "exit", 4) == 0) break;
    }
    fw_http_server_stop(srv);
    fw_http_server_destroy(srv);
    lrc_http_ctx_destroy(ctx.http);
    return 0;
}
