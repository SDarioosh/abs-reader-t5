#include "fake_http.h"

#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"

const char *fake_header(const rd_http_req_t *req, const char *name)
{
    for (int i = 0; i < req->nheaders; i++) {
        if (strcasecmp(req->headers[i].name, name) == 0) return req->headers[i].value;
    }
    return NULL;
}

const char *fake_path(const rd_http_req_t *req)
{
    const char *p = strstr(req->url, "://");
    p = p ? p + 3 : req->url;
    const char *slash = strchr(p, '/');
    return slash ? slash : "/";
}

void fake_respond(rd_http_resp_t *resp, int status, const char *body)
{
    resp->status = status;
    free(resp->body);
    resp->body = body ? strdup(body) : NULL;
    resp->body_len = body ? strlen(body) : 0;
    resp->content_length = (int64_t)resp->body_len;
}

bool fake_logged(const fake_http_t *f, const char *line)
{
    for (int i = 0; i < f->nreq && i < FAKE_LOG; i++) {
        if (strcmp(f->log[i], line) == 0) return true;
    }
    return false;
}

static void log_req(fake_http_t *f, const rd_http_req_t *req)
{
    if (f->nreq < FAKE_LOG) snprintf(f->log[f->nreq], sizeof(f->log[0]), "%s %s", req->method, fake_path(req));
    f->nreq++;
    if (req->body) snprintf(f->last_body, sizeof(f->last_body), "%.*s", (int)req->body_len, req->body);
}

static int fake_request(void *ctx, const rd_http_req_t *req, size_t max_body, rd_http_resp_t *resp)
{
    fake_http_t *f = ctx;
    log_req(f, req);
    f->last_max_body = max_body;
    if (f->down) {
        snprintf(resp->error, sizeof(resp->error), "connection refused");
        return -1;
    }
    f->handler(f, req, resp);
    if (resp->body_len > max_body) {
        rd_http_resp_free(resp);
        resp->status = 0;
        snprintf(resp->error, sizeof(resp->error), "body too large");
        return -1;
    }
    return 0;
}

static int fake_download(void *ctx, const rd_http_req_t *req, const char *dest, rd_http_progress_fn progress,
                         void *arg, rd_http_resp_t *resp)
{
    fake_http_t *f = ctx;
    log_req(f, req);
    char part[512];
    snprintf(part, sizeof(part), "%s.part", dest);
    /* Like the real transport: a resumed download continues the .part (the fake server
     * honours the Range unless ignore_range), anything else starts it again. */
    int64_t have = 0;
    struct stat st;
    if (req->resume && stat(part, &st) == 0 && st.st_size > 0) {
        have = (int64_t)st.st_size;
    } else {
        remove(part);
    }
    f->last_from = -1;
    if (f->down) {
        snprintf(resp->error, sizeof(resp->error), "connection refused");
        return -1;
    }
    f->handler(f, req, resp);
    if (resp->status < 200 || resp->status >= 300) return 0; /* error body kept, no file */
    int64_t total = (int64_t)resp->body_len;
    if (f->ignore_range || have > total) {
        have = 0; /* 200 with the whole file, or a .part that no longer fits: from byte 0 */
    }
    f->last_from = have;
    FILE *out = fopen(part, have ? "ab" : "wb");
    if (!out) {
        rd_http_resp_free(resp);
        resp->storage_error = true;
        snprintf(resp->error, sizeof(resp->error), "can't create %.60s", part);
        return -1;
    }
    int64_t done = have;
    while (done < total) {
        int64_t n = total - done < 1000 ? total - done : 1000;
        if (f->fail_after && done + n > f->fail_after) {
            fclose(out);
            if (!req->resume) remove(part);
            rd_http_resp_free(resp);
            snprintf(resp->error, sizeof(resp->error), "connection reset");
            return -1;
        }
        fwrite(resp->body + done, 1, (size_t)n, out);
        done += n;
        if (progress && !progress(done, total, arg)) {
            fclose(out);
            remove(part);
            rd_http_resp_free(resp);
            return -2;
        }
    }
    fclose(out);
    rd_http_resp_free(resp); /* the body is in the file, not in memory */
    if (rename(part, dest) != 0) {
        remove(part);
        resp->storage_error = true;
        return -1;
    }
    return 0;
}

void fake_http_init(fake_http_t *f, fake_handler_fn handler, void *arg)
{
    memset(f, 0, sizeof(*f));
    f->ops.request = fake_request;
    f->ops.download = fake_download;
    f->ops.ctx = f;
    f->handler = handler;
    f->arg = arg;
}

/* ---- fake ABS ---- */

void fake_abs_init(fake_abs_t *s, int64_t (*now)(void), const char *token)
{
    memset(s, 0, sizeof(*s));
    s->now = now;
    s->token = token;
    s->next_id = 1;
}

fake_rec_t *fake_abs_find(fake_abs_t *s, const char *item)
{
    for (int i = 0; i < (int)(sizeof(s->recs) / sizeof(s->recs[0])); i++) {
        if (s->recs[i].used && strcmp(s->recs[i].item, item) == 0) return &s->recs[i];
    }
    return NULL;
}

static fake_rec_t *find_or_add(fake_abs_t *s, const char *item)
{
    fake_rec_t *r = fake_abs_find(s, item);
    if (r) return r;
    for (int i = 0; i < (int)(sizeof(s->recs) / sizeof(s->recs[0])); i++) {
        if (!s->recs[i].used) {
            r = &s->recs[i];
            memset(r, 0, sizeof(*r));
            r->used = true;
            snprintf(r->id, sizeof(r->id), "prog-%d", s->next_id++);
            snprintf(r->item, sizeof(r->item), "%s", item);
            return r;
        }
    }
    return NULL;
}

fake_rec_t *fake_abs_put(fake_abs_t *s, const char *item, const char *loc, double prog, bool finished, int64_t at)
{
    fake_rec_t *r = find_or_add(s, item);
    snprintf(r->loc, sizeof(r->loc), "%s", loc ? loc : "");
    r->prog = prog;
    r->finished = finished;
    r->last_update = at ? at : s->now();
    return r;
}

static cJSON *rec_json(const fake_rec_t *r)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", r->id);
    cJSON_AddStringToObject(o, "libraryItemId", r->item);
    cJSON_AddNullToObject(o, "episodeId");
    cJSON_AddNumberToObject(o, "progress", 0);
    cJSON_AddBoolToObject(o, "isFinished", r->finished);
    cJSON_AddBoolToObject(o, "hideFromContinueListening", r->hidden);
    if (r->loc[0]) cJSON_AddStringToObject(o, "ebookLocation", r->loc);
    else cJSON_AddNullToObject(o, "ebookLocation");
    cJSON_AddNumberToObject(o, "ebookProgress", r->prog);
    cJSON_AddNumberToObject(o, "lastUpdate", (double)r->last_update);
    cJSON_AddNumberToObject(o, "startedAt", (double)r->last_update);
    cJSON_AddNullToObject(o, "finishedAt");
    return o;
}

static void respond_json(rd_http_resp_t *resp, cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    fake_respond(resp, 200, s);
    free(s);
    cJSON_Delete(o);
}

void fake_abs_handler(fake_http_t *f, const rd_http_req_t *req, rd_http_resp_t *resp)
{
    fake_abs_t *s = f->arg;
    int64_t now = s->now();
    time_t secs = (time_t)(now / 1000);
    struct tm tm;
    gmtime_r(&secs, &tm);
    strftime(resp->date, sizeof(resp->date), "%a, %d %b %Y %H:%M:%S GMT", &tm);

    char want[300];
    snprintf(want, sizeof(want), "Bearer %s", s->token);
    const char *auth = fake_header(req, "Authorization");
    if (!auth || strcmp(auth, want) != 0) {
        fake_respond(resp, 401, "Unauthorized");
        return;
    }
    const char *path = fake_path(req);
    const char *prefix = "/api/me/progress/";
    if (strncmp(path, prefix, strlen(prefix)) == 0) {
        const char *id = path + strlen(prefix);
        if (strcmp(req->method, "GET") == 0) {
            s->nget++;
            fake_rec_t *r = fake_abs_find(s, id);
            if (!r) fake_respond(resp, 404, "Not Found");
            else respond_json(resp, rec_json(r));
        } else if (strcmp(req->method, "PATCH") == 0) {
            s->npatch++;
            if (s->during_patch) s->during_patch(s->during_arg);
            if (s->patch_status) {
                fake_respond(resp, s->patch_status, "error");
                return;
            }
            cJSON *b = cJSON_Parse(f->last_body);
            fake_rec_t *r = find_or_add(s, id);
            const cJSON *loc = cJSON_GetObjectItem(b, "ebookLocation");
            snprintf(r->loc, sizeof(r->loc), "%s", cJSON_IsString(loc) ? loc->valuestring : "");
            r->prog = cJSON_GetObjectItem(b, "ebookProgress")->valuedouble;
            r->finished = cJSON_IsTrue(cJSON_GetObjectItem(b, "isFinished"));
            r->hidden = cJSON_IsTrue(cJSON_GetObjectItem(b, "hideFromContinueListening"));
            r->last_update = s->now(); /* stamped when the server gets it */
            cJSON_Delete(b);
            fake_respond(resp, 200, "OK");
        } else if (strcmp(req->method, "DELETE") == 0) {
            s->ndelete++;
            for (int i = 0; i < (int)(sizeof(s->recs) / sizeof(s->recs[0])); i++) {
                if (s->recs[i].used && strcmp(s->recs[i].id, id) == 0) {
                    s->recs[i].used = false;
                    fake_respond(resp, 200, "OK");
                    return;
                }
            }
            fake_respond(resp, 404, "Not Found");
        } else {
            fake_respond(resp, 405, "Method Not Allowed");
        }
        return;
    }
    if (strcmp(path, "/api/me") == 0 && strcmp(req->method, "GET") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", "u1");
        cJSON_AddStringToObject(o, "username", "reader");
        cJSON *list = cJSON_AddArrayToObject(o, "mediaProgress");
        for (int i = 0; i < (int)(sizeof(s->recs) / sizeof(s->recs[0])); i++) {
            if (s->recs[i].used) cJSON_AddItemToArray(list, rec_json(&s->recs[i]));
        }
        respond_json(resp, o);
        return;
    }
    fake_respond(resp, 404, "Not Found");
}
