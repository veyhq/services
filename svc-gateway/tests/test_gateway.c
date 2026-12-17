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

static void mock_backend_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    const char *tag = (const char *)user;
    if (strcmp(req->path, "/api/lyrics/providers") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "{\"service\":\"mock-lyrics\",\"providers\":[\"lrclib\"]}");
    } else if (strcmp(req->path, "/api/search") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "{\"service\":\"mock-ytm\",\"items\":[]}");
    } else {
        fw_buf b;
        fw_buf_init(&b);
        fw_buf_printf(&b, "{\"tag\":\"%s\",\"path\":\"%s\"}", tag ? tag : "", req->path ? req->path : "");
        fw_http_srv_resp_set_json(resp, 200, b.data ? b.data : "{}");
        fw_buf_free(&b);
    }
}

typedef struct gateway_config {
    char    *lyrics_origin;
    char    *ytm_origin;
    char    *cloud_origin;
    fw_http_client *http;
} gateway_config;

static void forward_proxy(const char *target_base, const fw_http_srv_req *req,
                          fw_http_srv_resp *resp, gateway_config *cfg) {
    fw_buf target_url;
    fw_buf_init(&target_url);
    fw_buf_printf(&target_url, "%s%s", target_base, req->path ? req->path : "");
    if (req->query && req->query[0]) {
        fw_buf_printf(&target_url, "?%s", req->query);
    }

    fw_http_request proxy_req;
    memset(&proxy_req, 0, sizeof(proxy_req));
    proxy_req.method = req->method;
    proxy_req.url = target_url.data;
    proxy_req.body = req->body;
    proxy_req.body_len = req->body_len;

    fw_http_response proxy_resp;
    memset(&proxy_resp, 0, sizeof(proxy_resp));
    fw_status st = fw_http_exec(cfg->http, &proxy_req, &proxy_resp);
    fw_buf_free(&target_url);

    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 502, "backend error");
        fw_http_response_free(&proxy_resp);
        return;
    }
    resp->status_code = proxy_resp.http_code;
    resp->content_type = proxy_resp.content_type ? proxy_resp.content_type : "application/json";
    if (proxy_resp.body.len > 0) {
        fw_buf_append(&resp->body, proxy_resp.body.data, proxy_resp.body.len);
    }
    fw_http_response_free(&proxy_resp);
}

static void test_gateway_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    gateway_config *cfg = (gateway_config *)user;
    if (strcmp(req->path, "/health") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-gateway\"}");
    } else if (strncmp(req->path, "/api/lyrics", 11) == 0) {
        forward_proxy(cfg->lyrics_origin, req, resp, cfg);
    } else if (strcmp(req->path, "/api/search") == 0) {
        forward_proxy(cfg->ytm_origin, req, resp, cfg);
    } else {
        fw_http_srv_resp_set_error(resp, 404, "route not found");
    }
}

int main(void) {
    /* 1. Spawn mock backend 1 (lyrics) */
    fw_http_server *mock_lyrics = fw_http_server_create("127.0.0.1", 0, mock_backend_router, (void *)"lyrics");
    CHK(mock_lyrics != NULL);
    CHK(fw_http_server_start(mock_lyrics) == FW_OK);
    uint16_t lyrics_port = fw_http_server_port(mock_lyrics);

    /* 2. Spawn mock backend 2 (ytm) */
    fw_http_server *mock_ytm = fw_http_server_create("127.0.0.1", 0, mock_backend_router, (void *)"ytm");
    CHK(mock_ytm != NULL);
    CHK(fw_http_server_start(mock_ytm) == FW_OK);
    uint16_t ytm_port = fw_http_server_port(mock_ytm);

    /* 3. Spawn gateway routing to mock backends */
    char l_origin[64], y_origin[64];
    snprintf(l_origin, sizeof(l_origin), "http://127.0.0.1:%u", (unsigned)lyrics_port);
    snprintf(y_origin, sizeof(y_origin), "http://127.0.0.1:%u", (unsigned)ytm_port);
    gateway_config cfg;
    cfg.lyrics_origin = l_origin;
    cfg.ytm_origin = y_origin;
    cfg.cloud_origin = "http://127.0.0.1:9999";
    cfg.http = fw_http_create(NULL);
    CHK(cfg.http != NULL);

    fw_http_server *gw = fw_http_server_create("127.0.0.1", 0, test_gateway_router, &cfg);
    CHK(gw != NULL);
    CHK(fw_http_server_start(gw) == FW_OK);
    uint16_t gw_port = fw_http_server_port(gw);

    /* Test gateway client requests */
    fw_http_client *client = fw_http_create(NULL);
    CHK(client != NULL);
    char url[256];

    /* Gateway /health */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/health", (unsigned)gw_port);
    fw_http_request req;
    memset(&req, 0, sizeof(req));
    req.url = url;
    fw_http_response resp;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "\"service\":\"svc-gateway\""));
    fw_http_response_free(&resp);

    /* Gateway /api/lyrics/providers -> proxied to mock_lyrics */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/lyrics/providers", (unsigned)gw_port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "\"service\":\"mock-lyrics\""));
    fw_http_response_free(&resp);

    /* Gateway /api/search -> proxied to mock_ytm */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/search", (unsigned)gw_port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "\"service\":\"mock-ytm\""));
    fw_http_response_free(&resp);

    /* 4. Test static file serving and HTTP Range request */
    const char *test_txt = "test_gateway_static.txt";
    FILE *tf = fopen(test_txt, "wb");
    CHK(tf != NULL);
    fwrite("0123456789ABCDEF", 1, 16, tf);
    fclose(tf);

    fw_http_srv_resp srv_resp;
    fw_http_srv_resp_init(&srv_resp);
    fw_http_srv_req srv_req;
    memset(&srv_req, 0, sizeof(srv_req));
    /* Full file */
    CHK(fw_http_srv_resp_serve_file(&srv_resp, test_txt, &srv_req));
    CHK(srv_resp.status_code == 200);
    CHK(srv_resp.body.len == 16);
    fw_http_srv_resp_free(&srv_resp);

    /* Range: bytes=4-7 */
    fw_http_srv_resp_init(&srv_resp);
    char *h_k[] = { "Range" };
    char *h_v[] = { "bytes=4-7" };
    srv_req.header_keys = h_k;
    srv_req.header_vals = h_v;
    srv_req.header_count = 1;
    CHK(fw_http_srv_resp_serve_file(&srv_resp, test_txt, &srv_req));
    CHK(srv_resp.status_code == 206);
    CHK(srv_resp.body.len == 4);
    CHK(memcmp(srv_resp.body.data, "4567", 4) == 0);
    fw_http_srv_resp_free(&srv_resp);
    remove(test_txt);

    /* Cleanup */
    fw_http_destroy(client);
    fw_http_server_destroy(gw);
    fw_http_destroy(cfg.http);
    fw_http_server_destroy(mock_lyrics);
    fw_http_server_destroy(mock_ytm);

    printf("test_svc_gateway: ALL PASSED\n");
    return 0;
}
