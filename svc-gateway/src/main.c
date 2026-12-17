#include "vey_fw_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct gateway_config {
    char    *lyrics_origin; /* default "http://127.0.0.1:4174" */
    char    *ytm_origin;    /* default "http://127.0.0.1:4175" */
    char    *cloud_origin;  /* default "https://vey.su" */
    char    *web_dir;       /* default "./web" */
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

    fw_http_header hdrs[16];
    size_t nh = 0;
    for (size_t i = 0; i < req->header_count && nh < 15; i++) {
        if (fw_strcasecmp(req->header_keys[i], "Host") == 0) continue;
        if (fw_strcasecmp(req->header_keys[i], "Content-Length") == 0) continue;
        hdrs[nh++] = (fw_http_header){ req->header_keys[i], req->header_vals[i] };
    }

    fw_http_request proxy_req;
    memset(&proxy_req, 0, sizeof(proxy_req));
    proxy_req.method = req->method;
    proxy_req.url = target_url.data;
    proxy_req.headers = hdrs;
    proxy_req.header_count = nh;
    proxy_req.body = req->body;
    proxy_req.body_len = req->body_len;

    fw_http_response proxy_resp;
    memset(&proxy_resp, 0, sizeof(proxy_resp));
    fw_status st = fw_http_exec(cfg->http, &proxy_req, &proxy_resp);
    fw_buf_free(&target_url);

    if (st != FW_OK) {
        fw_http_srv_resp_set_error(resp, 502, proxy_resp.error[0] ? proxy_resp.error : "backend unavailable");
        fw_http_response_free(&proxy_resp);
        return;
    }

    resp->status_code = proxy_resp.http_code;
    resp->content_type = proxy_resp.content_type ? proxy_resp.content_type : "application/json";
    if (proxy_resp.body.len > 0 && proxy_resp.body.data) {
        fw_buf_append(&resp->body, proxy_resp.body.data, proxy_resp.body.len);
    }
    fw_http_response_free(&proxy_resp);
}

static void gateway_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    gateway_config *cfg = (gateway_config *)user;
    if (strcmp(req->method, "OPTIONS") == 0) {
        resp->status_code = 204;
        return;
    }

    /* Health */
    if (strcmp(req->path, "/health") == 0 || strcmp(req->path, "/api/health") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-gateway\",\"version\":\"0.5.0\"}");
        return;
    }

    /* Route: /api/lyrics/* -> svc-lyrics */
    if (strncmp(req->path, "/api/lyrics", 11) == 0) {
        forward_proxy(cfg->lyrics_origin, req, resp, cfg);
        return;
    }

    /* Route: /api/search, /api/match, /api/browse, /api/home, /api/artist, /api/audio/*, /api/video -> svc-ytm */
    if (strcmp(req->path, "/api/search") == 0
        || strcmp(req->path, "/api/match") == 0
        || strcmp(req->path, "/api/browse") == 0
        || strcmp(req->path, "/api/home") == 0
        || strcmp(req->path, "/api/artist") == 0
        || strcmp(req->path, "/api/video") == 0
        || strncmp(req->path, "/api/audio/", 11) == 0) {
        forward_proxy(cfg->ytm_origin, req, resp, cfg);
        return;
    }

    /* Route: /api/account/*, /api/oauth/*, /api/catalog/* -> cloud backend */
    if (strncmp(req->path, "/api/account", 12) == 0
        || strncmp(req->path, "/api/oauth", 10) == 0
        || strncmp(req->path, "/api/catalog", 12) == 0) {
        forward_proxy(cfg->cloud_origin, req, resp, cfg);
        return;
    }

    /* Fallback: serve static files from web_dir (SPA fallback to index.html) */
    if (cfg->web_dir && cfg->web_dir[0]) {
        const char *rel_path = (req->path && req->path[0] == '/') ? req->path + 1 : (req->path ? req->path : "");
        if (!rel_path[0]) rel_path = "index.html";
        char file_buf[1024];
        snprintf(file_buf, sizeof(file_buf), "%s/%s", cfg->web_dir, rel_path);
        if (fw_http_srv_resp_serve_file(resp, file_buf, req)) return;

        /* SPA fallback: if file not found and path doesn't contain a dot, try index.html */
        if (!strchr(rel_path, '.')) {
            snprintf(file_buf, sizeof(file_buf), "%s/index.html", cfg->web_dir);
            if (fw_http_srv_resp_serve_file(resp, file_buf, req)) return;
        }
    }

    fw_http_srv_resp_set_error(resp, 404, "route not found");
}

int main(int argc, char **argv) {
    uint16_t port = 4173; /* mirrors vey default web-server port */
    gateway_config cfg;
    cfg.lyrics_origin = "http://127.0.0.1:4174";
    cfg.ytm_origin = "http://127.0.0.1:4175";
    cfg.cloud_origin = "https://vey.su";
    cfg.web_dir = "web";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--lyrics-origin") == 0 && i + 1 < argc) {
            cfg.lyrics_origin = argv[++i];
        } else if (strcmp(argv[i], "--ytm-origin") == 0 && i + 1 < argc) {
            cfg.ytm_origin = argv[++i];
        } else if (strcmp(argv[i], "--cloud-origin") == 0 && i + 1 < argc) {
            cfg.cloud_origin = argv[++i];
        } else if (strcmp(argv[i], "--web-dir") == 0 && i + 1 < argc) {
            cfg.web_dir = argv[++i];
        }
    }

    cfg.http = fw_http_create(NULL);
    if (!cfg.http) {
        fprintf(stderr, "svc-gateway: failed to initialize HTTP client\n");
        return 1;
    }

    fw_http_server *srv = fw_http_server_create("127.0.0.1", port, gateway_router, &cfg);
    if (!srv) {
        fprintf(stderr, "svc-gateway: failed to bind 127.0.0.1:%u\n", (unsigned)port);
        fw_http_destroy(cfg.http);
        return 1;
    }
    if (fw_http_server_start(srv) != FW_OK) {
        fprintf(stderr, "svc-gateway: failed to start server\n");
        fw_http_server_destroy(srv);
        fw_http_destroy(cfg.http);
        return 1;
    }
    printf("svc-gateway listening on http://127.0.0.1:%u\n", (unsigned)fw_http_server_port(srv));
    printf("  lyrics -> %s\n", cfg.lyrics_origin);
    printf("  ytm    -> %s\n", cfg.ytm_origin);
    printf("  cloud  -> %s\n", cfg.cloud_origin);
    fflush(stdout);

    char line[64];
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "quit", 4) == 0 || strncmp(line, "exit", 4) == 0) break;
    }

    fw_http_server_stop(srv);
    fw_http_server_destroy(srv);
    fw_http_destroy(cfg.http);
    return 0;
}
