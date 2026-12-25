#ifndef LESSMSI_C_H
#define LESSMSI_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
  #ifdef LESSMSI_BUILD_SHARED
    #define LESSMSI_API __declspec(dllexport)
  #else
    #define LESSMSI_API
  #endif
#else
  #define LESSMSI_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lessmsi_db_handle lessmsi_db_t;

/* Library version string (e.g. "3.1.0") */
LESSMSI_API const char* lessmsi_version(void);

/* Free any heap-allocated string returned by lessmsi_*_alloc functions */
LESSMSI_API void lessmsi_free_string(char* str);

/* Open/close an MSI, MSM, or MSP database */
LESSMSI_API lessmsi_db_t* lessmsi_open(const char* path, char* err_buf, size_t err_buf_len);
LESSMSI_API void lessmsi_close(lessmsi_db_t* db);

/* Returns newly allocated string (caller frees via lessmsi_free_string) or NULL on error */
LESSMSI_API char* lessmsi_get_package_version_alloc(lessmsi_db_t* db);
LESSMSI_API char* lessmsi_list_files_json_alloc(lessmsi_db_t* db, int msiexec_layout);
LESSMSI_API char* lessmsi_list_table_csv_alloc(lessmsi_db_t* db, const char* table_name);
LESSMSI_API char* lessmsi_list_table_json_alloc(lessmsi_db_t* db, const char* table_name);
LESSMSI_API char* lessmsi_export_registry_alloc(lessmsi_db_t* db, int expand_properties);
LESSMSI_API char* lessmsi_audit_json_alloc(lessmsi_db_t* db);

/* Extract all files to out_dir. mode: 0=Preserve, 1=Overwrite, 2=OverwriteFlat, 3=RenameFlat.
 * Returns number of files extracted (>=0), or -1 on fatal error. */
LESSMSI_API int lessmsi_extract(lessmsi_db_t* db, const char* out_dir, int mode,
                                int msiexec_layout, int continue_on_error,
                                char* err_buf, size_t err_buf_len);

#ifdef __cplusplus
}
#endif

#endif /* LESSMSI_C_H */
