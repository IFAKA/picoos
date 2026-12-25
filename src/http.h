/* http.c: the one HTTP client, over link.c. `web`, `get`, `date sync` and `ask` all use it. */
#ifndef PICOOS_HTTP_H
#define PICOOS_HTTP_H
#include <stddef.h>

#include "link.h"

#define HTTP_URL 384

struct http {
    /* the request */
    char url[HTTP_URL];       /* after a redirect: the address that answered */
    const char *method;       /* GET, HEAD or POST; only the first two follow redirects */
    const char *headers;      /* extra lines, each ending in \r\n, or NULL */
    const char *body;         /* or NULL */
    size_t body_len;
    const struct root *roots; /* NULL: the server's certificate is NOT checked, so send nothing secret */
    int nroots, wait_ms;
    /* the answer; both may be NULL, a 0 from either stops */
    int (*start)(struct http *h);
    int (*data)(struct http *h, const char *s, size_t n);
    int status, whole; /* whole: the body came to its end */
    long length;       /* -1: not told */
    char type[48];
    /* own use */
    char host[96], head[1024], raw[1024];
};

const char *http_run(struct http *h); /* NULL, or what went wrong */
int http_join(char *url, const char *link); /* follows a link of the page at url, in url; 0: cannot */
const char *http_why(int r); /* the words for an error of link_open */
int http_begins(const char *s, const char *prefix); /* ignores case */
void http_net_wait(void); /* just booted: Wi-Fi gets up to 15 s to join */
#endif
