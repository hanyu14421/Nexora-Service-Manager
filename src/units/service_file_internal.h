#ifndef NX_SERVICE_FILE_INTERNAL_H
#define NX_SERVICE_FILE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#include <nx/unit.h>

void nx_service_file_trim(char *text);
bool nx_service_file_name_from_path(const char *path, char *name, size_t cap);
bool nx_service_file_is_target_path(const char *path);
nx_status nx_service_file_parse_seconds_ms(const char *value, int min_ms, int max_ms,
                                           int *out_ms, char *error, size_t error_cap);
nx_status nx_service_file_add_dep(char (*list)[NX_UNIT_NAME_MAX], int *count,
                                  const char *value, char *error, size_t error_cap);
nx_status nx_service_file_add_environment(nx_unit_definition *definition, const char *value,
                                          char *error, size_t error_cap);
nx_status nx_service_file_parse_signal(const char *value, int *out, char *detail,
                                       size_t detail_cap);
nx_status nx_service_file_parse_type(const char *value, nx_service_type *type,
                                     char *error, size_t error_cap);
nx_status nx_service_file_env_assign(nx_unit_definition *definition, const char *token,
                                     char *error, size_t error_cap);
nx_status nx_service_file_load_environment_file(nx_unit_definition *definition,
                                                const char *path, char *error,
                                                size_t error_cap);

#endif
