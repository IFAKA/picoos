#ifndef KEYS_H
#define KEYS_H

/* byte(ms) returns the next input byte, or -1 on timeout/end; ms < 0 blocks. */
int keys_read(int (*byte)(int timeout_ms));

#endif
