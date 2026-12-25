/* A YouTube link, as a phone shares it, made into the one form the player takes. No Mac and no network. */
#include <stdio.h>
#include <string.h>

/* Writes the plain watch link of url's video to `to`: 1, or 0 when url is not a link to one YouTube video. */
static int ytlink(const char *url, char *to, size_t n)
{
    static const char *const starts[] = { "youtube.com/watch?", "youtube.com/shorts/", "youtube.com/live/",
                                          "youtube.com/embed/", "youtu.be/" };
    const char *host = "www.", *p = url, *id = NULL;
    if (strncmp(p, "https://", 8))
        return 0;
    p += 8;
    if (!strncmp(p, "music.", 6))
        host = "music.", p += 6;
    else if (!strncmp(p, "www.", 4))
        p += 4;
    else if (!strncmp(p, "m.", 2))
        p += 2;
    for (int i = 0; i < 5 && !id; i++)
        if (!strncmp(p, starts[i], strlen(starts[i])))
            id = p + strlen(starts[i]);
    if (id && id[-1] == '?') { /* watch?...v=ID: the id is one of the parameters */
        while (id && strncmp(id, "v=", 2))
            id = (id = strchr(id, '&')) ? id + 1 : NULL;
        id = id ? id + 2 : NULL;
    }
    if (!id || strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != 11 || !strchr("?&#/", id[11]))
        return 0;
    snprintf(to, n, "https://%syoutube.com/watch?v=%.11s", host, id);
    return 1;
}
