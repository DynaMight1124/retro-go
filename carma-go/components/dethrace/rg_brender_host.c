#include "brender.h"
#include "host.h"

// Drivers are registered statically. ESP-IDF has no host shared-library loader.
void *BR_RESIDENT_ENTRY HostImageLoad(char *name)
{
    return NULL;
}

void BR_RESIDENT_ENTRY HostImageUnload(void *image)
{
}

void *BR_RESIDENT_ENTRY HostImageLookupName(void *image, char *name, br_uint_32 hint)
{
    return NULL;
}

void *BR_RESIDENT_ENTRY HostImageLookupOrdinal(void *image, br_uint_32 ordinal)
{
    return NULL;
}
