/* Exercises the real svc-library handlers: main.c is included with its entry
 * point renamed, so the router and state run exactly as in the service. */
#define main svc_library_main
#include "../src/main.c"
#undef main

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static fw_http_client *g_client;

static fw_status http_call(const char *method, const char *url, const char *body, fw_http_response *resp) {
    fw_http_header hdrs[1] = { { "Content-Type", "application/json" } };
    fw_http_request req;
    memset(&req, 0, sizeof(req));
    req.method = method;
    req.url = url;
    if (body) {
        req.headers = hdrs;
        req.header_count = 1;
        req.body = body;
        req.body_len = strlen(body);
    }
    memset(resp, 0, sizeof(*resp));
    return fw_http_exec(g_client, &req, resp);
}

int main(void) {
    const char *state_path = "test_library_state.json";
    const char *storage_dir = "test_library_storage";
    remove(state_path);

    svc_library_state st;
    memset(&st, 0, sizeof(st));
    fw_mutex_init(&st.mu);
    st.storage_path = fw_strdup(state_path);
    st.storage_dir = fw_strdup(storage_dir);
    fw_fs_mkdir_p(st.storage_dir);

    fw_http_server *srv = fw_http_server_create("127.0.0.1", 0, library_router, &st);
    CHK(srv != NULL);
    CHK(fw_http_server_start(srv) == FW_OK);
    uint16_t port = fw_http_server_port(srv);

    g_client = fw_http_create(NULL);
    CHK(g_client != NULL);
    char url[256];
    fw_http_response resp;

    /* Tracks: insert then list. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/tracks", (unsigned)port);
    CHK(http_call("POST", url, "{\"id\":\"UlwfDIf8e3Q\",\"title\":\"Bumble Bee\",\"artist\":\"Bambee\",\"durationSecs\":197}", &resp) == FW_OK);
    CHK(resp.http_code == 200);
    fw_http_response_free(&resp);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "UlwfDIf8e3Q") && strstr(resp.body.data, "Bumble Bee"));
    fw_http_response_free(&resp);

    /* Favorites: toggle then list. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/favorites/UlwfDIf8e3Q", (unsigned)port);
    CHK(http_call("POST", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "\"favorite\":true"));
    fw_http_response_free(&resp);
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/favorites", (unsigned)port);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "UlwfDIf8e3Q"));
    fw_http_response_free(&resp);

    /* Playlists: create, get, add track, remove track. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/playlists", (unsigned)port);
    CHK(http_call("POST", url, "{\"id\":\"pl1\",\"title\":\"Road Trip\"}", &resp) == FW_OK);
    CHK(resp.http_code == 200);
    fw_http_response_free(&resp);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "\"id\":\"pl1\"") && strstr(resp.body.data, "Road Trip"));
    fw_http_response_free(&resp);

    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/playlists/pl1/tracks", (unsigned)port);
    CHK(http_call("POST", url, "{\"trackId\":\"UlwfDIf8e3Q\"}", &resp) == FW_OK);
    CHK(resp.http_code == 200);
    fw_http_response_free(&resp);
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/playlists/pl1", (unsigned)port);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "UlwfDIf8e3Q"));
    fw_http_response_free(&resp);

    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/playlists/pl1/remove", (unsigned)port);
    CHK(http_call("POST", url, "{\"trackId\":\"UlwfDIf8e3Q\"}", &resp) == FW_OK);
    CHK(resp.http_code == 200);
    fw_http_response_free(&resp);
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/library/playlists/pl1", (unsigned)port);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200 && strstr(resp.body.data, "UlwfDIf8e3Q") == NULL);
    fw_http_response_free(&resp);

    /* Blob storage: PUT then GET (with Range). */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/storage/covers/album.bin", (unsigned)port);
    CHK(http_call("PUT", url, "0123456789", &resp) == FW_OK);
    CHK(resp.http_code == 200);
    fw_http_response_free(&resp);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 200);
    CHK(resp.body.len == 10 && memcmp(resp.body.data, "0123456789", 10) == 0);
    fw_http_response_free(&resp);

    fw_http_header range_hdr[1] = { { "Range", "bytes=2-5" } };
    fw_http_request range_req;
    memset(&range_req, 0, sizeof(range_req));
    range_req.url = url;
    range_req.headers = range_hdr;
    range_req.header_count = 1;
    memset(&resp, 0, sizeof(resp));
    CHK(fw_http_exec(g_client, &range_req, &resp) == FW_OK);
    CHK(resp.http_code == 206);
    CHK(resp.body.len == 4 && memcmp(resp.body.data, "2345", 4) == 0);
    fw_http_response_free(&resp);

    /* Path traversal is rejected. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/api/storage/../secret", (unsigned)port);
    CHK(http_call("GET", url, NULL, &resp) == FW_OK);
    CHK(resp.http_code == 400 || resp.http_code == 404);
    fw_http_response_free(&resp);

    /* Persisted state round-trips through a fresh instance. */
    save_state_locked(&st);
    svc_library_state reloaded;
    memset(&reloaded, 0, sizeof(reloaded));
    fw_mutex_init(&reloaded.mu);
    reloaded.storage_path = fw_strdup(state_path);
    reloaded.storage_dir = fw_strdup(storage_dir);
    load_state(&reloaded);
    CHK(reloaded.track_count == 1);
    CHK(strcmp(reloaded.tracks[0].id, "UlwfDIf8e3Q") == 0);
    CHK(reloaded.playlist_count == 1);
    CHK(strcmp(reloaded.playlists[0].title, "Road Trip") == 0);

    for (size_t i = 0; i < reloaded.track_count; i++) free_track(&reloaded.tracks[i]);
    free(reloaded.tracks);
    for (size_t i = 0; i < reloaded.playlist_count; i++) free_playlist(&reloaded.playlists[i]);
    free(reloaded.playlists);
    free(reloaded.storage_path);
    free(reloaded.storage_dir);
    fw_mutex_deinit(&reloaded.mu);

    fw_http_destroy(g_client);
    fw_http_server_destroy(srv);
    for (size_t i = 0; i < st.track_count; i++) free_track(&st.tracks[i]);
    free(st.tracks);
    for (size_t i = 0; i < st.playlist_count; i++) free_playlist(&st.playlists[i]);
    free(st.playlists);
    free(st.storage_path);
    free(st.storage_dir);
    fw_mutex_deinit(&st.mu);
    remove(state_path);
    remove("test_library_storage/covers/album.bin");
    printf("test_svc_library: ALL PASSED\n");
    return 0;
}
