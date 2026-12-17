#include "vey_fw_server.h"
#include "vey_fw_fs.h"
#include "vey_fw_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct lib_track {
    char    *id;
    char    *title;
    char    *artist;
    char    *album;
    char    *thumbnail_url;
    uint64_t duration_secs;
    bool     favorite;
    uint64_t played_at_ms;
} lib_track;

typedef struct lib_playlist {
    char    *id;
    char    *title;
    char   **track_ids;
    size_t   track_count;
} lib_playlist;

typedef struct svc_library_state {
    fw_mutex      mu;
    lib_track    *tracks;
    size_t        track_count;
    size_t        track_cap;
    lib_playlist *playlists;
    size_t        playlist_count;
    char         *storage_path;
    char         *storage_dir;
} svc_library_state;

static void free_track(lib_track *t) {
    if (!t) return;
    free(t->id);
    free(t->title);
    free(t->artist);
    free(t->album);
    free(t->thumbnail_url);
    memset(t, 0, sizeof(*t));
}

static void free_playlist(lib_playlist *p) {
    if (!p) return;
    free(p->id);
    free(p->title);
    for (size_t i = 0; i < p->track_count; i++) free(p->track_ids[i]);
    free(p->track_ids);
    memset(p, 0, sizeof(*p));
}

static lib_track *find_track(svc_library_state *st, const char *id) {
    if (!id) return NULL;
    for (size_t i = 0; i < st->track_count; i++) {
        if (st->tracks[i].id && strcmp(st->tracks[i].id, id) == 0) return &st->tracks[i];
    }
    return NULL;
}

static void save_state_locked(svc_library_state *st) {
    if (!st->storage_path) return;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    yyjson_mut_val *t_arr = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < st->track_count; i++) {
        const lib_track *t = &st->tracks[i];
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "id", t->id ? t->id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", t->title ? t->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", t->artist ? t->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", t->album ? t->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", t->thumbnail_url ? t->thumbnail_url : "");
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", t->duration_secs);
        yyjson_mut_obj_add_bool(mdoc, item, "favorite", t->favorite);
        yyjson_mut_obj_add_uint(mdoc, item, "playedAtMs", t->played_at_ms);
        yyjson_mut_arr_append(t_arr, item);
    }
    yyjson_mut_obj_add_val(mdoc, root, "tracks", t_arr);

    yyjson_mut_val *p_arr = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < st->playlist_count; i++) {
        const lib_playlist *p = &st->playlists[i];
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "id", p->id ? p->id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", p->title ? p->title : "");
        yyjson_mut_val *ids = yyjson_mut_arr(mdoc);
        for (size_t k = 0; k < p->track_count; k++) {
            yyjson_mut_arr_add_strcpy(mdoc, ids, p->track_ids[k]);
        }
        yyjson_mut_obj_add_val(mdoc, item, "trackIds", ids);
        yyjson_mut_arr_append(p_arr, item);
    }
    yyjson_mut_obj_add_val(mdoc, root, "playlists", p_arr);

    size_t len = 0;
    char *json = yyjson_mut_write(mdoc, YYJSON_WRITE_PRETTY, &len);
    yyjson_mut_doc_free(mdoc);
    if (json) {
        FILE *f = fopen(st->storage_path, "wb");
        if (f) {
            fwrite(json, 1, len, f);
            fclose(f);
        }
        free(json);
    }
}

static void load_state(svc_library_state *st) {
    if (!st->storage_path) return;
    FILE *f = fopen(st->storage_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size <= 0) { fclose(f); return; }
    rewind(f);
    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';

    yyjson_doc *doc = yyjson_read(buf, got, 0);
    free(buf);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);

    yyjson_val *tracks = yyjson_obj_get(root, "tracks");
    if (tracks && yyjson_is_arr(tracks)) {
        size_t idx, max;
        yyjson_val *item;
        yyjson_arr_foreach(tracks, idx, max, item) {
            const char *id = fw_json_str(item, "id");
            if (!id || !id[0]) continue;
            lib_track t;
            memset(&t, 0, sizeof(t));
            t.id = fw_strdup(id);
            t.title = fw_strdup(fw_json_str(item, "title"));
            t.artist = fw_strdup(fw_json_str(item, "artist"));
            t.album = fw_strdup(fw_json_str(item, "album"));
            t.thumbnail_url = fw_strdup(fw_json_str(item, "thumbnailUrl"));
            fw_json_u64(item, "durationSecs", &t.duration_secs);
            fw_json_bool(item, "favorite", &t.favorite);
            fw_json_u64(item, "playedAtMs", &t.played_at_ms);

            lib_track *items = (lib_track *)realloc(st->tracks, (st->track_count + 1) * sizeof(*items));
            if (items) {
                st->tracks = items;
                st->tracks[st->track_count++] = t;
            } else {
                free_track(&t);
            }
        }
    }

    yyjson_val *playlists = yyjson_obj_get(root, "playlists");
    if (playlists && yyjson_is_arr(playlists)) {
        size_t idx, max;
        yyjson_val *item;
        yyjson_arr_foreach(playlists, idx, max, item) {
            const char *id = fw_json_str(item, "id");
            if (!id || !id[0]) continue;
            lib_playlist p;
            memset(&p, 0, sizeof(p));
            p.id = fw_strdup(id);
            p.title = fw_strdup(fw_json_str(item, "title"));
            yyjson_val *ids = yyjson_obj_get(item, "trackIds");
            if (ids && yyjson_is_arr(ids)) {
                size_t ii, im;
                yyjson_val *tval;
                yyjson_arr_foreach(ids, ii, im, tval) {
                    const char *tid = yyjson_get_str(tval);
                    if (tid && tid[0]) {
                        char **arr = (char **)realloc(p.track_ids, (p.track_count + 1) * sizeof(char *));
                        if (arr) {
                            p.track_ids = arr;
                            p.track_ids[p.track_count++] = fw_strdup(tid);
                        }
                    }
                }
            }
            lib_playlist *pitems = (lib_playlist *)realloc(st->playlists, (st->playlist_count + 1) * sizeof(*pitems));
            if (pitems) {
                st->playlists = pitems;
                st->playlists[st->playlist_count++] = p;
            } else {
                free_playlist(&p);
            }
        }
    }
    yyjson_doc_free(doc);
}

/* ---------------------------------------------------------------- handlers */

static void handle_health(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    (void)req; (void)st;
    fw_http_srv_resp_set_json(resp, 200, "{\"status\":\"ok\",\"service\":\"svc-library\",\"version\":\"0.5.0\"}");
}

static void handle_get_tracks(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    (void)req;
    fw_mutex_lock(&st->mu);
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < st->track_count; i++) {
        const lib_track *t = &st->tracks[i];
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "id", t->id ? t->id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", t->title ? t->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", t->artist ? t->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", t->album ? t->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", t->thumbnail_url ? t->thumbnail_url : "");
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", t->duration_secs);
        yyjson_mut_obj_add_bool(mdoc, item, "favorite", t->favorite);
        yyjson_mut_obj_add_uint(mdoc, item, "playedAtMs", t->played_at_ms);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    fw_mutex_unlock(&st->mu);

    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static void handle_post_track(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing body");
        return;
    }
    yyjson_doc *doc = yyjson_read(req->body, req->body_len, 0);
    if (!doc) {
        fw_http_srv_resp_set_error(resp, 400, "invalid json");
        return;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *id = fw_json_str(root, "id");
    if (!id) id = fw_json_str(root, "videoId");
    if (!id || !id[0]) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "missing track id");
        return;
    }

    fw_mutex_lock(&st->mu);
    lib_track *t = find_track(st, id);
    if (t) {
        const char *s;
        if ((s = fw_json_str(root, "title")) != NULL) { free(t->title); t->title = fw_strdup(s); }
        if ((s = fw_json_str(root, "artist")) != NULL) { free(t->artist); t->artist = fw_strdup(s); }
        if ((s = fw_json_str(root, "album")) != NULL) { free(t->album); t->album = fw_strdup(s); }
        if ((s = fw_json_str(root, "thumbnailUrl")) != NULL) { free(t->thumbnail_url); t->thumbnail_url = fw_strdup(s); }
        uint64_t dur = 0;
        if (fw_json_u64(root, "durationSecs", &dur)) t->duration_secs = dur;
        bool fav = false;
        if (fw_json_bool(root, "favorite", &fav)) t->favorite = fav;
    } else {
        lib_track nt;
        memset(&nt, 0, sizeof(nt));
        nt.id = fw_strdup(id);
        const char *s;
        s = fw_json_str(root, "title"); nt.title = fw_strdup(s ? s : "");
        s = fw_json_str(root, "artist"); nt.artist = fw_strdup(s ? s : "");
        s = fw_json_str(root, "album"); nt.album = fw_strdup(s ? s : "");
        s = fw_json_str(root, "thumbnailUrl"); nt.thumbnail_url = fw_strdup(s ? s : "");
        fw_json_u64(root, "durationSecs", &nt.duration_secs);
        fw_json_bool(root, "favorite", &nt.favorite);
        nt.played_at_ms = fw_unix_ms();

        lib_track *items = (lib_track *)realloc(st->tracks, (st->track_count + 1) * sizeof(*items));
        if (items) {
            st->tracks = items;
            st->tracks[st->track_count++] = nt;
        } else {
            free_track(&nt);
        }
    }
    save_state_locked(st);
    fw_mutex_unlock(&st->mu);
    yyjson_doc_free(doc);

    fw_http_srv_resp_set_json(resp, 200, "{\"success\":true}");
}

static void handle_toggle_favorite(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    const char *id = NULL;
    char *allocated_id = NULL;
    if (strncmp(req->path, "/api/library/favorites/", 23) == 0) {
        id = req->path + 23;
    } else {
        allocated_id = fw_http_srv_req_query_param(req, "id");
        id = allocated_id;
    }
    if (!id || !id[0]) {
        free(allocated_id);
        fw_http_srv_resp_set_error(resp, 400, "missing track id");
        return;
    }

    fw_mutex_lock(&st->mu);
    lib_track *t = find_track(st, id);
    bool now_fav = false;
    if (t) {
        t->favorite = !t->favorite;
        now_fav = t->favorite;
    } else {
        /* Add as favorite with minimal metadata */
        lib_track nt;
        memset(&nt, 0, sizeof(nt));
        nt.id = fw_strdup(id);
        nt.title = fw_strdup("");
        nt.artist = fw_strdup("");
        nt.album = fw_strdup("");
        nt.thumbnail_url = fw_strdup("");
        nt.favorite = true;
        now_fav = true;
        lib_track *items = (lib_track *)realloc(st->tracks, (st->track_count + 1) * sizeof(*items));
        if (items) {
            st->tracks = items;
            st->tracks[st->track_count++] = nt;
        } else {
            free_track(&nt);
        }
    }
    save_state_locked(st);
    fw_mutex_unlock(&st->mu);
    free(allocated_id);

    char res_buf[64];
    snprintf(res_buf, sizeof(res_buf), "{\"favorite\":%s}", now_fav ? "true" : "false");
    fw_http_srv_resp_set_json(resp, 200, res_buf);
}

static void handle_get_favorites(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    (void)req;
    fw_mutex_lock(&st->mu);
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < st->track_count; i++) {
        const lib_track *t = &st->tracks[i];
        if (!t->favorite) continue;
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, item, "id", t->id ? t->id : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "title", t->title ? t->title : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "artist", t->artist ? t->artist : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "album", t->album ? t->album : "");
        yyjson_mut_obj_add_strcpy(mdoc, item, "thumbnailUrl", t->thumbnail_url ? t->thumbnail_url : "");
        yyjson_mut_obj_add_uint(mdoc, item, "durationSecs", t->duration_secs);
        yyjson_mut_obj_add_bool(mdoc, item, "favorite", true);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    fw_mutex_unlock(&st->mu);

    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static lib_playlist *find_playlist(svc_library_state *st, const char *id) {
    if (!id) return NULL;
    for (size_t i = 0; i < st->playlist_count; i++) {
        if (st->playlists[i].id && strcmp(st->playlists[i].id, id) == 0) return &st->playlists[i];
    }
    return NULL;
}

static void playlist_add_to_json(yyjson_mut_doc *mdoc, yyjson_mut_val *item, const lib_playlist *p) {
    yyjson_mut_obj_add_strcpy(mdoc, item, "id", p->id ? p->id : "");
    yyjson_mut_obj_add_strcpy(mdoc, item, "title", p->title ? p->title : "");
    yyjson_mut_val *ids = yyjson_mut_arr(mdoc);
    for (size_t k = 0; k < p->track_count; k++) {
        yyjson_mut_arr_add_strcpy(mdoc, ids, p->track_ids[k]);
    }
    yyjson_mut_obj_add_val(mdoc, item, "trackIds", ids);
}

static void handle_get_playlists(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    (void)req;
    fw_mutex_lock(&st->mu);
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, arr);
    for (size_t i = 0; i < st->playlist_count; i++) {
        yyjson_mut_val *item = yyjson_mut_obj(mdoc);
        playlist_add_to_json(mdoc, item, &st->playlists[i]);
        yyjson_mut_arr_append(arr, item);
    }
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    fw_mutex_unlock(&st->mu);
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "[]");
    free(out_json);
}

static void handle_post_playlist(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st) {
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing body");
        return;
    }
    yyjson_doc *doc = yyjson_read(req->body, req->body_len, 0);
    if (!doc) {
        fw_http_srv_resp_set_error(resp, 400, "invalid json");
        return;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *id = fw_json_str(root, "id");
    const char *title = fw_json_str(root, "title");
    if (!id || !id[0]) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "missing playlist id");
        return;
    }

    fw_mutex_lock(&st->mu);
    lib_playlist *p = find_playlist(st, id);
    if (!p) {
        lib_playlist np;
        memset(&np, 0, sizeof(np));
        np.id = fw_strdup(id);
        np.title = fw_strdup(title ? title : "");
        lib_playlist *items = (lib_playlist *)realloc(st->playlists, (st->playlist_count + 1) * sizeof(*items));
        if (items) {
            st->playlists = items;
            st->playlists[st->playlist_count++] = np;
            p = &st->playlists[st->playlist_count - 1];
        } else {
            free_playlist(&np);
        }
    } else if (title) {
        free(p->title);
        p->title = fw_strdup(title);
    }
    yyjson_val *ids = yyjson_obj_get(root, "trackIds");
    if (p && ids && yyjson_is_arr(ids)) {
        for (size_t i = 0; i < p->track_count; i++) free(p->track_ids[i]);
        free(p->track_ids);
        p->track_ids = NULL;
        p->track_count = 0;
        size_t idx, max;
        yyjson_val *tval;
        yyjson_arr_foreach(ids, idx, max, tval) {
            const char *tid = yyjson_get_str(tval);
            if (!tid || !tid[0]) continue;
            char **arr = (char **)realloc(p->track_ids, (p->track_count + 1) * sizeof(char *));
            if (arr) {
                p->track_ids = arr;
                p->track_ids[p->track_count++] = fw_strdup(tid);
            }
        }
    }
    save_state_locked(st);
    fw_mutex_unlock(&st->mu);
    yyjson_doc_free(doc);
    fw_http_srv_resp_set_json(resp, 200, "{\"success\":true}");
}

static void handle_get_playlist(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st,
                                const char *id) {
    (void)req;
    fw_mutex_lock(&st->mu);
    lib_playlist *p = find_playlist(st, id);
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    if (p) playlist_add_to_json(mdoc, root, p);
    char *out_json = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    fw_mutex_unlock(&st->mu);
    if (!p) {
        free(out_json);
        fw_http_srv_resp_set_error(resp, 404, "playlist not found");
        return;
    }
    fw_http_srv_resp_set_json(resp, 200, out_json ? out_json : "{}");
    free(out_json);
}

static void handle_playlist_track(const fw_http_srv_req *req, fw_http_srv_resp *resp,
                                  svc_library_state *st, const char *id, bool remove_mode) {
    if (!req->body || req->body_len == 0) {
        fw_http_srv_resp_set_error(resp, 400, "missing body");
        return;
    }
    yyjson_doc *doc = yyjson_read(req->body, req->body_len, 0);
    if (!doc) {
        fw_http_srv_resp_set_error(resp, 400, "invalid json");
        return;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *track_id = fw_json_str(root, "trackId");
    if (!track_id) track_id = fw_json_str(root, "id");
    if (!track_id || !track_id[0]) {
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 400, "missing trackId");
        return;
    }
    fw_mutex_lock(&st->mu);
    lib_playlist *p = find_playlist(st, id);
    if (!p) {
        fw_mutex_unlock(&st->mu);
        yyjson_doc_free(doc);
        fw_http_srv_resp_set_error(resp, 404, "playlist not found");
        return;
    }
    if (remove_mode) {
        for (size_t i = 0; i < p->track_count; i++) {
            if (strcmp(p->track_ids[i], track_id) == 0) {
                free(p->track_ids[i]);
                memmove(&p->track_ids[i], &p->track_ids[i + 1], (p->track_count - i - 1) * sizeof(char *));
                p->track_count--;
                break;
            }
        }
    } else {
        char **arr = (char **)realloc(p->track_ids, (p->track_count + 1) * sizeof(char *));
        if (arr) {
            p->track_ids = arr;
            p->track_ids[p->track_count++] = fw_strdup(track_id);
        }
    }
    save_state_locked(st);
    fw_mutex_unlock(&st->mu);
    yyjson_doc_free(doc);
    fw_http_srv_resp_set_json(resp, 200, "{\"success\":true}");
}

static const char *storage_key_from_path(const char *path) {
    const char *prefix = "/api/storage/";
    size_t plen = strlen(prefix);
    if (strncmp(path, prefix, plen) != 0) return NULL;
    const char *key = path + plen;
    return key[0] ? key : NULL;
}

static bool storage_key_is_safe(const char *key) {
    if (!key || !key[0]) return false;
    const char *p = key;
    while ((p = strstr(p, "..")) != NULL) {
        bool start_ok = p == key || p[-1] == '/' || p[-1] == '\\';
        bool end_ok = p[2] == '\0' || p[2] == '/' || p[2] == '\\';
        if (start_ok && end_ok) return false;
        p += 2;
    }
    return key[0] != '/';
}

static void handle_storage_get(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st,
                               const char *key) {
    char *file_path = fw_fs_join_path(st->storage_dir, key);
    bool ok = file_path && fw_http_srv_resp_serve_file(resp, file_path, req);
    free(file_path);
    if (!ok) fw_http_srv_resp_set_error(resp, 404, "object not found");
}

static void handle_storage_put(const fw_http_srv_req *req, fw_http_srv_resp *resp, svc_library_state *st,
                               const char *key) {
    char *file_path = fw_fs_join_path(st->storage_dir, key);
    if (!file_path) {
        fw_http_srv_resp_set_error(resp, 500, "path allocation failed");
        return;
    }
    /* Ensure parent directories exist. */
    char *slash = strrchr(file_path, '/');
    char *bslash = strrchr(file_path, '\\');
    if (!slash || (bslash && bslash > slash)) slash = bslash;
    if (slash) {
        char saved = *slash;
        *slash = '\0';
        fw_fs_mkdir_p(file_path);
        *slash = saved;
    }
    bool ok = fw_fs_write_file(file_path, req->body, req->body_len);
    free(file_path);
    if (!ok) {
        fw_http_srv_resp_set_error(resp, 500, "failed to store object");
        return;
    }
    fw_http_srv_resp_set_json(resp, 200, "{\"success\":true}");
}

static void library_router(const fw_http_srv_req *req, fw_http_srv_resp *resp, void *user) {
    svc_library_state *st = (svc_library_state *)user;
    if (strcmp(req->method, "OPTIONS") == 0) {
        resp->status_code = 204;
        return;
    }
    if (strcmp(req->path, "/health") == 0 || strcmp(req->path, "/api/health") == 0) {
        handle_health(req, resp, st);
    } else if (strcmp(req->path, "/api/library/tracks") == 0) {
        if (strcmp(req->method, "POST") == 0) handle_post_track(req, resp, st);
        else handle_get_tracks(req, resp, st);
    } else if (strcmp(req->path, "/api/library/favorites") == 0) {
        handle_get_favorites(req, resp, st);
    } else if (strncmp(req->path, "/api/library/favorites", 22) == 0 && strcmp(req->method, "POST") == 0) {
        handle_toggle_favorite(req, resp, st);
    } else if (strcmp(req->path, "/api/library/playlists") == 0) {
        if (strcmp(req->method, "POST") == 0) handle_post_playlist(req, resp, st);
        else handle_get_playlists(req, resp, st);
    } else if (strncmp(req->path, "/api/library/playlists/", 23) == 0) {
        const char *rest = req->path + 23;
        char id[256];
        snprintf(id, sizeof(id), "%s", rest);
        char *tracks_suffix = strstr(id, "/tracks");
        char *remove_suffix = strstr(id, "/remove");
        if (tracks_suffix) {
            *tracks_suffix = '\0';
            handle_playlist_track(req, resp, st, id, false);
        } else if (remove_suffix) {
            *remove_suffix = '\0';
            handle_playlist_track(req, resp, st, id, true);
        } else {
            handle_get_playlist(req, resp, st, id);
        }
    } else if (strncmp(req->path, "/api/storage/", 13) == 0) {
        const char *key = storage_key_from_path(req->path);
        if (!storage_key_is_safe(key)) {
            fw_http_srv_resp_set_error(resp, 400, "invalid storage key");
        } else if (strcmp(req->method, "PUT") == 0 || strcmp(req->method, "POST") == 0) {
            handle_storage_put(req, resp, st, key);
        } else {
            handle_storage_get(req, resp, st, key);
        }
    } else {
        fw_http_srv_resp_set_error(resp, 404, "route not found");
    }
}

int main(int argc, char **argv) {
    uint16_t port = 4176;
    const char *storage = "library_data.json";
    const char *storage_dir = "storage";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--storage") == 0 && i + 1 < argc) {
            storage = argv[++i];
        } else if (strcmp(argv[i], "--storage-dir") == 0 && i + 1 < argc) {
            storage_dir = argv[++i];
        }
    }
    svc_library_state st;
    memset(&st, 0, sizeof(st));
    fw_mutex_init(&st.mu);
    st.storage_path = fw_strdup(storage);
    st.storage_dir = fw_strdup(storage_dir);
    fw_fs_mkdir_p(st.storage_dir);
    load_state(&st);

    fw_http_server *srv = fw_http_server_create("127.0.0.1", port, library_router, &st);
    if (!srv) {
        fprintf(stderr, "svc-library: failed to bind 127.0.0.1:%u\n", (unsigned)port);
        free(st.storage_path);
        fw_mutex_deinit(&st.mu);
        return 1;
    }
    if (fw_http_server_start(srv) != FW_OK) {
        fprintf(stderr, "svc-library: failed to start server\n");
        fw_http_server_destroy(srv);
        free(st.storage_path);
        fw_mutex_deinit(&st.mu);
        return 1;
    }
    printf("svc-library listening on http://127.0.0.1:%u (storage: %s)\n",
           (unsigned)fw_http_server_port(srv), st.storage_path);
    fflush(stdout);

    char line[64];
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "quit", 4) == 0 || strncmp(line, "exit", 4) == 0) break;
    }

    fw_http_server_stop(srv);
    fw_http_server_destroy(srv);
    for (size_t i = 0; i < st.track_count; i++) free_track(&st.tracks[i]);
    free(st.tracks);
    for (size_t i = 0; i < st.playlist_count; i++) free_playlist(&st.playlists[i]);
    free(st.playlists);
    free(st.storage_path);
    free(st.storage_dir);
    fw_mutex_deinit(&st.mu);
    return 0;
}
