#include <nx/version.h>

#define NX_VERSION_FALLBACK "0.0.0-unknown"
#define NX_BUILD_TYPE_FALLBACK "unknown"

#ifdef NX_VERSION_STR
static const char nx_version[] = NX_VERSION_STR;
#else
static const char nx_version[] = NX_VERSION_FALLBACK;
#endif

#ifdef NX_BUILD_TYPE_STR
static const char nx_build_type[] = NX_BUILD_TYPE_STR;
#else
static const char nx_build_type[] = NX_BUILD_TYPE_FALLBACK;
#endif

const char *nx_version_string(void)
{
    return nx_version;
}

const char *nx_build_type_string(void)
{
    return nx_build_type;
}

const char *nx_abi_version_string(void)
{
    return "6";
}
