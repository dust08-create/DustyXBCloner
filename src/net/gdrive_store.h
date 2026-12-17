#ifndef DUSTYXBCLONER_NET_GDRIVE_STORE_H
#define DUSTYXBCLONER_NET_GDRIVE_STORE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "gdrive_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Rename-Safe Launch-Directory Persistence for oauth.json & token.json
 *
 * Resolves paths relative to the Xbox launch directory (derived from
 * handoff->launch_path / XeImageFileName by stripping the trailing executable
 * name, with \??\D:\ fallback) so renaming the install folder never breaks
 * OAuth or token file resolution.
 *
 * Zero dynamic allocation (64 MB stock Xbox safe).
 */

#define DXB_GDRIVE_OAUTH_FILENAME "oauth.json"
#define DXB_GDRIVE_TOKEN_FILENAME "token.json"
#define DXB_GDRIVE_PATH_MAX       256u
#define DXB_GDRIVE_FILE_IO_MAX    2048u

/* Optional file I/O vtable for host unit tests (NULL uses Xbox kernel thunks). */
typedef struct {
    int  (*read_file)(void *user, const char *path, uint8_t *buf, size_t cap, size_t *out_len);
    int  (*write_file)(void *user, const char *path, const uint8_t *buf, size_t len);
} dxb_file_io_ops_t;

/*
 * Resolve `filename` inside the directory containing `launch_path`.
 * Example:
 *   launch_path = "\Device\Harddisk0\Partition1\Apps\MyCloner\default.xbe"
 *   filename    = "oauth.json"
 *   out         = "\Device\Harddisk0\Partition1\Apps\MyCloner\oauth.json"
 * If launch_path is NULL/empty or has no backslash, falls back to "\??\D:\<filename>".
 * Rejects filenames containing '\', '/', ':', or "..".
 */
bool dxb_gdrive_resolve_launch_path(const char *launch_path,
                                    const char *filename,
                                    char *out,
                                    size_t out_cap);

/* Pure JSON serializer/parser for oauth.json ({client_id, client_secret}). */
size_t dxb_gdrive_oauth_serialize_json(const dxb_gdrive_creds_t *creds,
                                       char *out_buf,
                                       size_t out_cap);
bool   dxb_gdrive_oauth_parse_json(const char *json,
                                   size_t json_len,
                                   dxb_gdrive_creds_t *creds);

/* Load/save oauth.json and token.json in the launch directory. */
bool dxb_gdrive_store_load_oauth(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 dxb_gdrive_creds_t *creds_out);
bool dxb_gdrive_store_save_oauth(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 const dxb_gdrive_creds_t *creds);
bool dxb_gdrive_store_load_token(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 dxb_gdrive_oauth_t *oauth_out);
bool dxb_gdrive_store_save_token(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 const dxb_gdrive_oauth_t *oauth);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_GDRIVE_STORE_H */
