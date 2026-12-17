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

static void test_ytm_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    (void)user;
    if (strcmp(req->method, "OPTIONS") == 0) {
        resp->status_code = 204;
        return;
    }
    if (strcmp(req->path, "/health") == 0 || strcmp(req->path, "/api/health") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-ytm\",\"version\":\"0.5.0\"}");
    } else if (strcmp(req->path, "/api/search") == 0) {
        char *q = fw_http_srv_req_query_param(req, "q");
        if (!q || !q[0]) {
            free(q);
            fw_http_srv_resp_set_error(resp, 400, "missing q parameter");
            return;
        }
        fw_buf out;
        fw_buf_init(&out);
        fw_buf_printf(&out, "[{\"videoId\":\"Test1234567\",\"title\":\"%s\",\"artist\":\"Artist\"}]", q);
        free(q);
        fw_http_srv_resp_set_json(resp, 200, out.data ? out.data : "[]");
        fw_buf_free(&out);
    } else if (strncmp(req->path, "/api/audio/", 11) == 0) {
        const char *id = req->path + 11;
        if (strlen(id) != 11) {
            fw_http_srv_resp_set_error(resp, 400, "invalid id");
            return;
        }
        resp->status_code = 200;
        resp->content_type = "audio/ogg; codecs=opus";
        fw_buf_puts(&resp->body, "OggS-fake-opus-bytes");
    } else if (strcmp(req->path, "/api/match") == 0) {
        char *q = fw_http_srv_req_query_param(req, "q");
        fw_buf out; fw_buf_init(&out);
        fw_buf_printf(&out, "[{\"videoId\":\"Matched12345\",\"title\":\"%s\"}]", q ? q : "");
        free(q);
        fw_http_srv_resp_set_json(resp, 200, out.data ? out.data : "[]");
        fw_buf_free(&out);
    } else if (strcmp(req->path, "/api/browse") == 0) {
        fw_http_srv_resp_set_json(resp, 200, "[{\"videoId\":\"Browse12345\",\"title\":\"Browse item\"}]");
    } else {
        fw_http_srv_resp_set_error(resp, 404, "not found");
    }
}

int main(void) {
    /* Port 0: dynamic OS port assignment */
    fw_http_server *srv = fw_http_server_create("127.0.0.1", 0, test_ytm_router, NULL);
    CHK(srv != NULL);
    CHK(fw_http_server_start(srv) == FW_OK);
    uint16_t port = fw_http_server_port(srv);
    CHK(port > 0);

    fw_http_client *client = fw_http_create(NULL);
    CHK(client != NULL);
    char url[256];

    /* 1. GET /health */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/health", (unsigned)port);
    fw_http_request req;
    memset(&req, 0, sizeof(req));
    req.url = url;
    fw_http_response resp;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "\"service\":\"svc-ytm\"") != NULL);
    fw_http_response_free(&resp);

    /* 2. GET /api/search?q=Bumble+Bee */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/search?q=Bumble+Bee", (unsigned)port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "Test1234567") != NULL);
    CHK(strstr(resp.body.data, "Bumble Bee") != NULL);
    fw_http_response_free(&resp);

    /* 3. GET /api/audio/UlwfDIf8e3Q */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/audio/UlwfDIf8e3Q", (unsigned)port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(resp.content_type && strstr(resp.content_type, "audio/ogg") != NULL);
    CHK(resp.body.len == strlen("OggS-fake-opus-bytes"));
    fw_http_response_free(&resp);

    /* 4. GET /api/match?q=Bambee */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/match?q=Bambee", (unsigned)port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "Matched12345") != NULL);
    fw_http_response_free(&resp);

    /* 5. GET /api/browse */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/browse", (unsigned)port);
    memset(&req, 0, sizeof(req));
    req.url = url;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(client, &req, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(strstr(resp.body.data, "Browse12345") != NULL);
    fw_http_response_free(&resp);

    fw_http_destroy(client);
    fw_http_server_destroy(srv);
    printf("test_svc_ytm: ALL PASSED\n");
    return 0;
}
