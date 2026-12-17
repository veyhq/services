#include "lrc_pipeline.h"
#include "vey_fw_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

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
    const char *cand_text = fw_json_str(root, "candidate");
    if (!ref_text || !cand_text) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "expected reference and candidate");
        return;
    }
    lrc_validation_result vr;
    fw_status st = lrc_validate_lyrics_candidate(ref_text, strlen(ref_text), cand_text, strlen(cand_text), &vr);
    yyjson_doc_free(doc);
    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 500, "validation error");
        return;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *mroot = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, mroot);
    yyjson_mut_obj_add_bool(mdoc, mroot, "accepted", vr.accepted);
    yyjson_mut_obj_add_real(mdoc, mroot, "sequenceSimilarity", vr.sequence_similarity);
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    lrc_validation_result_free(&vr);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "{}");
    free(out_json);
}

static void test_lyrics_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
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
    } else {
        fw_http_srv_resp_set_error(resp, 404, "not found");
    }
}

int main(void) {
    svc_lyrics_ctx ctx = { NULL };
    /* Port 0: OS dynamically assigns a free port */
    fw_http_server *srv = fw_http_server_create("127.0.0.1", 0, test_lyrics_router, &ctx);
    CHK(srv != NULL);
    CHK(fw_http_server_start(srv) == FW_OK);
    uint16_t port = fw_http_server_port(srv);
    CHK(port > 0);

    /* Test client HTTP requests against the live embedded microservice */
    fw_http_client *client = fw_http_create(NULL);
    CHK(client != NULL);
    char url[256];

    /* 1. /health */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/health", (unsigned)port);
    fw_http_request req;
    memset(&req, 0, sizeof(req));
    req.url = url;
    fw_http_response resp;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "\"service\":\"svc-lyrics\"") != NULL);
    fw_http_response_free(&resp);

    /* 2. /api/lyrics/providers */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/lyrics/providers", (unsigned)port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "lrclib") != NULL);
    CHK(strstr(resp.body.data, "unison") != NULL);
    fw_http_response_free(&resp);

    /* 3. POST /api/lyrics/validate */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/lyrics/validate", (unsigned)port);
    const char post_body[] = "{\"reference\":\"hello world\",\"candidate\":\"hello world\"}";
    fw_http_header hdrs[1] = { { "Content-Type", "application/json" } };
    memset(&req, 0, sizeof(req));
    req.method = "POST";
    req.url = url;
    req.headers = hdrs;
    req.header_count = 1;
    req.body = post_body;
    req.body_len = strlen(post_body);
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "\"accepted\":true") != NULL);
    fw_http_response_free(&resp);

    /* Cleanup */
    fw_http_destroy(client);
    fw_http_server_destroy(srv);
    printf("test_svc_lyrics: ALL PASSED\n");
    return 0;
}
