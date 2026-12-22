#include <stdio.h>
#include <string.h>

#include "os.h"

int main(int argc, char **argv)
{
    const char *root = "disk";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) {
            root = argv[++i];
        } else {
            fprintf(stderr, "usage: picoos-mac [--root DIR]\n");
            return 2;
        }
    }
    int r = plat_init(root);
    if (r != PLAT_OK) {
        fprintf(stderr, "picoos: cannot open root %s: %s\n", root, fs_error(r));
        return 1;
    }
    net_boot();
    shell_run();
    plat_shutdown();
    return 0;
}
