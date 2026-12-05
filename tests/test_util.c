#include <string.h>

#include "alarmd.h"

int main(void)
{
    const char *version = alarmd_version();

    if (version == NULL || version[0] == '\0')
        return 1;
    if (strcmp(version, ALARMD_VERSION) != 0)
        return 1;
    return 0;
}
