/* link.c: one connection to a server, plain or TLS 1.2, for the text web and for apps. */
#ifndef PICOOS_LINK_H
#define PICOOS_LINK_H
#include <stddef.h>
struct root { const unsigned char *der; unsigned len; }; /* a certificate authority */
enum { LINK_ROOTS_ASK = 3, LINK_ROOTS = 6 };
extern const struct root link_roots[LINK_ROOTS]; /* roots.c; `ask` takes the first ones, `mail` all */
/* With roots, the server's certificate must lead to one of them and carry the host's name. NULL: it is NOT checked.
 * PLAT_OK, the error of plat_tcp_open, or PLAT_EIO: no secure connection. */
int link_open(const char *host, int port, int secure, const struct root *roots, int n);
int link_secure(const char *host, const struct root *roots, int n); /* turns the open plain connection into TLS */
int link_send(const void *p, size_t n);
long link_recv(void *p, size_t n, int ms); /* bytes, 0 = none within ms, < 0 closed */
void link_close(void);
size_t link_ram(void);
#endif
