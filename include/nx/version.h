#ifndef NX_VERSION_H
#define NX_VERSION_H

#ifdef __cplusplus
extern "C" {
#endif

/* Increment whenever an installed public struct changes size or field layout.
 * New fields are append-only; existing field offsets must not move. */
#define NX_ABI_VERSION 1

const char *nx_version_string(void);
const char *nx_abi_version_string(void);
const char *nx_build_type_string(void);

#ifdef __cplusplus
}
#endif

#endif
