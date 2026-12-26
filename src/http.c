#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "os.h"

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int http_begins(const char *s, const char *prefix)
{
    while (*prefix && lower(*s) == lower(*prefix))
        s++, prefix++;
    return !*prefix;
}

/* "https://host:port/path" in h->url: fills h->host, returns the path. */
static const char *split(struct http *h, int *secure, int *port)
{
    *secure = http_begins(h->url, "https://");
    const char *p = h->url + (*secure ? 8 : 7);
    size_t n = strcspn(p, "/:?#");
    if (!n || n >= sizeof h->host)
        return NULL;
    memcpy(h->host, p, n);
    h->host[n] = '\0';
    p += n;
    *port = *secure ? 443 : 80;
    if (*p == ':') {
        *port = 0;
        for (p++; *p >= '0' && *p <= '9'; p++)
            *port = *port * 10 + *p - '0';
    }
    return p;
}

int http_join(char *url, const char *link)
{
    char to[HTTP_URL];
    int n;
    if (http_begins(link, "http://") || http_begins(link, "https://")) {
        n = snprintf(to, sizeof to, "%s", link);
    } else if (link[0] == '/' && link[1] == '/') {
        n = snprintf(to, sizeof to, "https:%s", link);
    } else if (strchr(link, ':') && strcspn(link, ":") < strcspn(link, "/?#")) {
        return 0; /* mailto: and friends */
    } else {
        const char *after = strstr(url, "://");
        if (!after)
            return 0; /* a mail has no address of its own */
        after += 3;
        size_t host = (size_t)(after - url) + strcspn(after, "/?#");
        size_t keep = host;
        if (link[0] == '?') {
            keep = strcspn(url, "?#");
        } else if (link[0] != '/') {
            size_t path_end = strcspn(url, "?#");
            for (size_t i = host; i < path_end; i++)
                if (url[i] == '/')
                    keep = i + 1;
        }
        n = snprintf(to, sizeof to, "%.*s%s%s", (int)keep, url,
                     link[0] != '/' && link[0] != '?' && keep == host ? "/" : "", link);
    }
    if (n <= 0 || (size_t)n >= sizeof to)
        return 0;
    to[strcspn(to, "#")] = '\0';
    memcpy(url, to, sizeof to);
    return 1;
}

void http_net_wait(void)
{
    for (int i = 0; i < 150 && plat_wifi_state() == PLAT_WIFI_JOINING; i++)
        plat_sleep(100);
}

static const char *send_request(struct http *h, const char *path)
{
    char length[48] = "";
    if (h->body)
        snprintf(length, sizeof length, "Content-Length: %u\r\n", (unsigned)h->body_len);
    int n = snprintf(h->raw, sizeof h->raw,
                     "%s %s%.*s HTTP/1.1\r\nHost: %s\r\nUser-Agent: picoos/1\r\nAccept: */*\r\n"
                     "Accept-Encoding: identity\r\nConnection: close\r\n%s",
                     h->method, *path == '/' ? "" : "/", (int)strcspn(path, "#"), path, h->host, length);
    int bad = n >= (int)sizeof h->raw || link_send(h->raw, (size_t)n) != PLAT_OK;
    if (!bad && h->headers)
        bad = link_send(h->headers, strlen(h->headers)) != PLAT_OK;
    bad = bad || link_send("\r\n", 2) != PLAT_OK;
    for (size_t at = 0; !bad && h->body && at < h->body_len; at += 1024)
        bad = link_send(h->body + at, h->body_len - at < 1024 ? h->body_len - at : 1024) != PLAT_OK;
    return bad ? "could not send" : NULL;
}

/* One header line, in h->head. Returns 1 when it moved h->url. */
static int header(struct http *h, int *chunked)
{
    char *s = h->head;
    if (!h->status) {
        const char *sp = strchr(s, ' ');
        h->status = sp ? atoi(sp + 1) : 0;
    } else if (http_begins(s, "date: ")) {
        clock_sync(s + 6);
    } else if (http_begins(s, "content-type: ")) {
        snprintf(h->type, sizeof h->type, "%.47s", s + 14);
    } else if (http_begins(s, "content-length: ")) {
        h->length = atol(s + 16);
    } else if (http_begins(s, "transfer-encoding: ")) {
        *chunked = strstr(s, "chunked") != NULL;
    } else if (http_begins(s, "location: ") && h->status / 100 == 3 && *h->method != 'P') {
        return http_join(h->url, s + 10);
    }
    return 0;
}

/* Reads the answer. Returns NULL, or what went wrong; *moved: go to h->url instead. */
static const char *receive(struct http *h, int *moved)
{
    enum { HEAD, SIZE, SIZE_REST, DATA, DATA_END, PLAIN } at = HEAD;
    size_t line = 0;
    int chunked = 0, waited = 0;
    unsigned long left = 0;
    for (;;) {
        if (term_stop_key(*h->method != 'P')) /* not q while Claude thinks: the next line may be typed already */
            return "stopped";
        long got = link_recv(h->raw, sizeof h->raw, 250); /* short, so that a key to stop is seen */
        if (got == 0 && (waited += 250) < h->wait_ms)
            continue;
        if (got <= 0) {
            h->whole = got < 0 && at == PLAIN && h->length < 0;
            return !h->status || at == HEAD ? "no answer" : h->whole ? NULL : "the connection was cut";
        }
        waited = 0;
        for (long i = 0; i < got;) {
            char c = h->raw[i];
            if (at == HEAD) {
                i++;
                if (c != '\n') {
                    if (c != '\r' && line + 1 < sizeof h->head)
                        h->head[line++] = c;
                    continue;
                }
                h->head[line] = '\0';
                if (line) {
                    *moved |= header(h, &chunked);
                    line = 0;
                    continue;
                }
                if (h->status == 100) { /* "go on": the real answer follows */
                    h->status = 0;
                    continue;
                }
                if (*moved)
                    return NULL;
                h->whole = *h->method == 'H' || (!chunked && h->length == 0);
                if ((h->start && !h->start(h)) || h->whole)
                    return NULL;
                at = chunked ? SIZE : PLAIN;
                left = h->length > 0 ? (unsigned long)h->length : 0;
            } else if (at == SIZE || at == SIZE_REST) {
                i++;
                int d = c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1;
                if (c == '\n') {
                    h->whole = !left;
                    if (!left)
                        return NULL;
                    at = DATA;
                } else if (at == SIZE && d >= 0) {
                    left = left * 16 + (unsigned long)d;
                } else if (c != '\r') {
                    at = SIZE_REST; /* an extension */
                }
            } else if (at == DATA_END) {
                i++;
                if (c == '\n')
                    at = SIZE;
            } else {
                size_t n = (size_t)(got - i);
                int told = at == DATA || h->length > 0;
                if (told && n > left)
                    n = left;
                if (h->data && !h->data(h, h->raw + i, n))
                    return NULL;
                i += (long)n;
                if (told && !(left -= n)) {
                    if (at == PLAIN) {
                        h->whole = 1;
                        return NULL;
                    }
                    at = DATA_END;
                }
            }
        }
    }
}

const char *http_why(int r)
{
    return r == PLAT_ENOENT      ? "no such server"
           : r == PLAT_ENODEV    ? "no network (type: wifi)"
           : r == PLAT_ETIMEDOUT ? "no answer"
                                 : "secure connection failed";
}

const char *http_run(struct http *h)
{
    for (int hops = 0; hops < 6; hops++) {
        int secure, port, moved = 0;
        const char *path = split(h, &secure, &port);
        if (!path)
            return "bad address";
        h->status = h->whole = 0;
        h->length = -1;
        h->type[0] = '\0';
        int r = link_open(h->host, port, secure, h->roots, h->nroots);
        const char *why = r == PLAT_OK ? send_request(h, path) : http_why(r);
        if (!why)
            why = receive(h, &moved);
        link_close();
        if (why || !moved)
            return why;
    }
    return "too many redirects";
}
