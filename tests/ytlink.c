/* The links a phone shares -> the plain link the player takes (src/ytlink.h). */
#include "ytlink.h"

static int bad;

static void is(const char *url, const char *want)
{
    char got[64] = "";
    if (!ytlink(url, got, sizeof got))
        got[0] = '\0';
    if (strcmp(got, want))
        bad = 1, printf("ytlink: %s: got '%s', want '%s'\n", url, got, want);
}

#define W "https://www.youtube.com/watch?v=dQw4w9_-XcQ"

int main(void)
{
    is(W, W);
    is(W "&t=42s", W);
    is("https://youtube.com/watch?si=abc&v=dQw4w9_-XcQ", W);
    is("https://m.youtube.com/watch?v=dQw4w9_-XcQ#x", W);
    is("https://youtu.be/dQw4w9_-XcQ?si=AbC&t=3", W);
    is("https://youtube.com/shorts/dQw4w9_-XcQ?feature=share", W);
    is("https://www.youtube.com/live/dQw4w9_-XcQ?si=a", W);
    is("https://www.youtube.com/embed/dQw4w9_-XcQ", W);
    is("https://music.youtube.com/watch?v=dQw4w9_-XcQ&si=a", "https://music.youtube.com/watch?v=dQw4w9_-XcQ");
    is("https://youtu.be/dQw4w9_-Xc", "");
    is("https://youtu.be/dQw4w9_-XcQQ", "");
    is("https://www.youtube.com/watch?list=PL1", "");
    is("https://www.youtube.com/@name", "");
    is("https://example.com/watch?v=dQw4w9_-XcQ", "");
    return bad;
}
