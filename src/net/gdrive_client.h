#ifndef DUSTYXBCLONER_NET_GDRIVE_CLIENT_H
#define DUSTYXBCLONER_NET_GDRIVE_CLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "tls_client.h"
#include "../boot/handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Direct-from-Xbox Google Drive Client (Slice 4)
 *
 * - Google OAuth 2.0 Device Authorization Flow (RFC 8628) using the
 *   non-sensitive `drive.file` scope (zero hardcoded client secrets).
 * - Saves/loads refresh tokens as JSON (intended for D:\DustyXBCloner\token.json).
 * - Finds or creates the user's root `DustyXBCloner` folder via Drive API v3.
 * - Streams 256 KiB-aligned chunks via `uploadType=resumable` with full
 *   `308 Resume Incomplete` + `Content-Range: bytes *\/<total>` disconnect recovery.
 * - Zero dynamic heap allocation (strictly 64 MB stock Xbox safe).
 */

#define DXB_GDRIVE_SCOPE            "https://www.googleapis.com/auth/drive.file"
#define DXB_GDRIVE_ROOT_FOLDER_NAME "DustyXBCloner"
#define DXB_GDRIVE_TOKEN_PATH       "D:\\DustyXBCloner\\token.json"
#define DXB_GDRIVE_CHUNK_ALIGN      (256u * 1024u) /* Google Drive resumable chunk multiple */

#define DXB_GDRIVE_CODE_MAX         256u
#define DXB_GDRIVE_USER_CODE_MAX    32u
#define DXB_GDRIVE_URL_MAX          256u
#define DXB_GDRIVE_TOKEN_MAX        512u
#define DXB_GDRIVE_ID_MAX           128u
#define DXB_GDRIVE_URI_MAX          512u
#define DXB_GDRIVE_CRED_MAX         160u

typedef enum {
    DXB_GDRIVE_OK           = 0,
    DXB_GDRIVE_PENDING      = 1,  /* authorization_pending / slow_down */
    DXB_GDRIVE_ERR_INVALID  = -1,
    DXB_GDRIVE_ERR_NET      = -2,
    DXB_GDRIVE_ERR_HTTP     = -3,
    DXB_GDRIVE_ERR_PARSE    = -4,
    DXB_GDRIVE_ERR_EXPIRED  = -5,
    DXB_GDRIVE_ERR_DENIED   = -6,
    DXB_GDRIVE_ERR_AUTH     = -7,
    DXB_GDRIVE_ERR_ALIGN    = -8,
    DXB_GDRIVE_ERR_QUOTA    = -9,  /* Drive storageQuota too small */
    DXB_GDRIVE_ERR_SPACE    = -10  /* restore target partition too small/missing */
} dxb_gdrive_err_t;

typedef enum {
    DXB_GDRIVE_AUTH_IDLE = 0,
    DXB_GDRIVE_AUTH_PENDING,
    DXB_GDRIVE_AUTH_AUTHORIZED,
    DXB_GDRIVE_AUTH_EXPIRED,
    DXB_GDRIVE_AUTH_DENIED
} dxb_gdrive_auth_state_t;

typedef struct {
    const char    *method;         /* "GET", "POST", "PUT" */
    const char    *host;           /* e.g. "oauth2.googleapis.com" */
    uint16_t       port;           /* 443 */
    const char    *path;           /* e.g. "/device/code" */
    const char    *content_type;   /* optional */
    const char    *bearer_token;   /* optional */
    const char    *content_range;  /* optional, e.g. "bytes 0-262143/524288" */
    const char    *range_hdr;      /* optional, e.g. "bytes=0-65535" */
    const uint8_t *body;
    size_t         body_len;
} dxb_https_req_t;

typedef struct {
    int      status_code;
    char     location[DXB_GDRIVE_URI_MAX];
    char     range_hdr[64];
    uint8_t *body;
    size_t   body_cap;
    size_t   body_len;
} dxb_https_resp_t;

/* Pluggable HTTPS request transport (dxb_https_over_tls on Xbox; mock on host). */
typedef struct {
    int (*request)(void *user, const dxb_https_req_t *req, dxb_https_resp_t *resp);
} dxb_https_ops_t;

typedef struct {
    char client_id[DXB_GDRIVE_CRED_MAX];
    char client_secret[DXB_GDRIVE_CRED_MAX]; /* optional for TV/limited-input OAuth clients */
} dxb_gdrive_creds_t;

typedef struct {
    dxb_gdrive_auth_state_t state;
    char     device_code[DXB_GDRIVE_CODE_MAX];
    char     user_code[DXB_GDRIVE_USER_CODE_MAX];
    char     verification_url[DXB_GDRIVE_URL_MAX];
    uint32_t expires_in_sec;
    uint32_t poll_interval_sec;
    char     access_token[DXB_GDRIVE_TOKEN_MAX];
    char     refresh_token[DXB_GDRIVE_TOKEN_MAX];
    uint32_t token_expires_in_sec;
} dxb_gdrive_oauth_t;

typedef struct {
    dxb_https_ops_t    https;
    void              *https_user;
    dxb_gdrive_creds_t creds;
    dxb_gdrive_oauth_t oauth;
    char               root_folder_id[DXB_GDRIVE_ID_MAX];
    uint8_t            resp_buf[4096]; /* static JSON response scratch (zero malloc) */
} dxb_gdrive_client_t;

typedef struct {
    char     upload_host[DXB_TLS_HOST_MAX];
    char     upload_path[DXB_GDRIVE_URI_MAX];
    char     file_id[DXB_GDRIVE_ID_MAX];
    uint64_t total_size;
    uint64_t offset;
    bool     active;
    bool     complete;
} dxb_gdrive_upload_t;

/* Initialize client with runtime-supplied OAuth credentials (never hardcoded). */
void dxb_gdrive_init(dxb_gdrive_client_t *gd,
                     const dxb_https_ops_t *https,
                     void *https_user,
                     const char *client_id,
                     const char *client_secret);

/* Step 1: Start Google OAuth 2.0 Device Flow -> populates user_code + verification_url. */
dxb_gdrive_err_t dxb_gdrive_device_start(dxb_gdrive_client_t *gd);

/* Step 2: Poll oauth2.googleapis.com/token until authorized, expired, or denied. */
dxb_gdrive_err_t dxb_gdrive_device_poll(dxb_gdrive_client_t *gd);

/* Renew access_token from saved refresh_token. */
dxb_gdrive_err_t dxb_gdrive_refresh_token(dxb_gdrive_client_t *gd);

/* Serialize/parse token.json for D:\DustyXBCloner\token.json persistence. */
size_t dxb_gdrive_token_serialize_json(const dxb_gdrive_oauth_t *oauth,
                                       char *out_buf,
                                       size_t out_cap);
bool   dxb_gdrive_token_parse_json(const char *json,
                                   size_t json_len,
                                   dxb_gdrive_oauth_t *oauth);

/* Find or create root "DustyXBCloner" folder in user's Google Drive. */
dxb_gdrive_err_t dxb_gdrive_ensure_root_folder(dxb_gdrive_client_t *gd);

/* Resumable upload lifecycle (POST session -> 256 KiB-aligned PUT chunks -> 308 recovery). */
dxb_gdrive_err_t dxb_gdrive_upload_begin(dxb_gdrive_client_t *gd,
                                         const char *filename,
                                         const char *mime_type,
                                         uint64_t total_size,
                                         dxb_gdrive_upload_t *up);
dxb_gdrive_err_t dxb_gdrive_upload_chunk(dxb_gdrive_client_t *gd,
                                         dxb_gdrive_upload_t *up,
                                         const uint8_t *chunk,
                                         size_t chunk_len);
dxb_gdrive_err_t dxb_gdrive_upload_query_resume(dxb_gdrive_client_t *gd,
                                                dxb_gdrive_upload_t *up);

/* Range download for streaming restore from Google Drive. */
dxb_gdrive_err_t dxb_gdrive_download_range(dxb_gdrive_client_t *gd,
                                           const char *file_id,
                                           uint64_t start,
                                           uint64_t end_inclusive,
                                           uint8_t *out_buf,
                                           size_t out_cap,
                                           size_t *out_len);


/* --- Storage quota, restore space, multi-console layout --- */

#define DXB_GDRIVE_CONSOLE_ID_MAX 33u /* 32 hex chars + NUL */
#define DXB_GDRIVE_BLOB_NAME_MAX  69u /* 64 hex chars + ".oxc" + NUL */
#define DXB_GDRIVE_ENTRY_NAME_MAX 128u

typedef struct {
    uint64_t limit;     /* 0 when unlimited (Drive omits limit) */
    uint64_t usage;
    uint64_t remaining; /* limit - usage, 0 when unlimited or full */
    bool     unlimited;
} dxb_gdrive_quota_t;

/* Parse a Drive about?fields=storageQuota body (limit/usage may be
 * JSON strings or bare integers) and check remaining >= needed +
 * margin, overflow-safe. Pure: no network, host-testable. Returns
 * DXB_GDRIVE_OK, DXB_GDRIVE_ERR_QUOTA, or DXB_GDRIVE_ERR_PARSE. */
dxb_gdrive_err_t dxb_gdrive_parse_quota(const char *json, size_t json_len,
                                        uint64_t needed_bytes,
                                        uint64_t margin_bytes,
                                        dxb_gdrive_quota_t *quota_out);

/* GET https://www.googleapis.com/drive/v3/about?fields=storageQuota
 * and apply the same check. Call before starting a backup upload. */
dxb_gdrive_err_t dxb_gdrive_check_quota(dxb_gdrive_client_t *gd,
                                        uint64_t needed_bytes,
                                        uint64_t margin_bytes,
                                        dxb_gdrive_quota_t *quota_out);

/* Validate a checkpoint manifest.json against the detected target
 * partitions before a restore writes anything. Manifest shape:
 * {"partitions":[{"index":2,"label":"C","length_bytes":N},...],
 *  "total_bytes":N}
 * ("partition_index"/"required_bytes"/"size_bytes" also accepted;
 * label may be "C", "C:" or "Partition2".) Every listed partition
 * must be present and readable in handoff with
 * target.length_bytes >= required_bytes, and total_bytes (if given)
 * must fit the sum of the matched targets. Pure: no network.
 * Note: handoff carries no writable flag, so writability itself is
 * still enforced by the restore path, not here. */
dxb_gdrive_err_t dxb_gdrive_check_restore_space(
    const char *manifest_json, size_t manifest_len,
    const oxos_handoff_block_t *handoff);

/* Derive the non-reversible console_id: first 32 hex chars (128 bits)
 * of SHA-256 over a domain separator plus the supplied EEPROM bytes.
 * Raw EEPROM/HDD-key bytes never appear in the output. out needs
 * DXB_GDRIVE_CONSOLE_ID_MAX bytes. */
bool dxb_gdrive_console_id(const uint8_t *eeprom, size_t eeprom_len,
                           char *out, size_t out_cap);

/* Format console.json (non-secret metadata only). console_id must be
 * 16-32 lowercase/uppercase hex chars or nothing is written.
 * kernel_version may be NULL. Returns bytes written, 0 on error. */
size_t dxb_gdrive_format_console_json(char *out, size_t out_cap,
                                      const char *console_id,
                                      uint32_t ram_mb,
                                      const char *kernel_version,
                                      const oxos_handoff_block_t *handoff);

/* "<sha256>.oxc" content-addressed blob name. sha256_hex must be
 * exactly 64 hex chars; output is lowercased. */
bool dxb_gdrive_blob_name(const char *sha256_hex, char *out, size_t out_cap);

/* Find-or-create a named folder under parent_id ("root" allowed). */
dxb_gdrive_err_t dxb_gdrive_ensure_folder(dxb_gdrive_client_t *gd,
                                          const char *parent_id,
                                          const char *name,
                                          char *id_out, size_t id_cap);

typedef struct {
    char consoles_id[DXB_GDRIVE_ID_MAX];
    char console_id_folder[DXB_GDRIVE_ID_MAX];
    char checkpoints_id[DXB_GDRIVE_ID_MAX];
    char checkpoint_id[DXB_GDRIVE_ID_MAX];
    char blobs_id[DXB_GDRIVE_ID_MAX];
} dxb_gdrive_layout_t;

/* Ensure, under the already-resolved root folder:
 *   consoles/<console_id>/checkpoints/<timestamp>/  and  blobs/
 * console_id is validated as hex and timestamp as [0-9A-Za-z._-]
 * so neither can smuggle raw identifiers or path separators. */
dxb_gdrive_err_t dxb_gdrive_ensure_console_layout(
    dxb_gdrive_client_t *gd, const char *console_id,
    const char *timestamp, dxb_gdrive_layout_t *layout_out);

/* Resumable upload into an explicit parent folder (the root-folder
 * dxb_gdrive_upload_begin is this with gd->root_folder_id). */
dxb_gdrive_err_t dxb_gdrive_upload_begin_in_folder(
    dxb_gdrive_client_t *gd, const char *parent_id, const char *filename,
    const char *mime_type, uint64_t total_size, dxb_gdrive_upload_t *up);

/* Look up blobs/<sha256>.oxc under blobs_id. On DXB_GDRIVE_OK,
 * *found_out says whether a non-trashed blob already exists (then
 * id_out holds its file id and the upload can be skipped). */
dxb_gdrive_err_t dxb_gdrive_find_blob(dxb_gdrive_client_t *gd,
                                      const char *blobs_id,
                                      const char *sha256_hex,
                                      char *id_out, size_t id_cap,
                                      bool *found_out);

/* Upload a whole in-memory blob unless it already exists in blobs/
 * (deduplication). Sets *skipped_out when the upload was skipped.
 * For streamed/large blobs use find_blob + upload_begin_in_folder +
 * upload_chunk directly. */
dxb_gdrive_err_t dxb_gdrive_upload_blob_if_missing(
    dxb_gdrive_client_t *gd, const char *blobs_id, const char *sha256_hex,
    const uint8_t *data, size_t data_len, bool *skipped_out);

/* Upload console.json into consoles/<console_id>/ (small, one chunk). */
dxb_gdrive_err_t dxb_gdrive_upload_console_json(
    dxb_gdrive_client_t *gd, const char *console_folder_id,
    const char *console_id, uint32_t ram_mb, const char *kernel_version,
    const oxos_handoff_block_t *handoff);

typedef struct {
    char id[DXB_GDRIVE_ID_MAX];
    char name[DXB_GDRIVE_ENTRY_NAME_MAX];
    char modified_time[32]; /* RFC 3339, as Drive returns it */
} dxb_gdrive_entry_t;

/* Sort entries newest-first (modified_time descending, then name
 * descending so timestamp-named checkpoints order correctly even
 * when Drive timestamps tie). */
void dxb_gdrive_sort_entries_newest_first(dxb_gdrive_entry_t *entries,
                                          size_t count);

/* List non-trashed children of parent_id, newest-first, into the
 * caller's fixed array. *count_out receives the number stored
 * (capped at max_entries). */
dxb_gdrive_err_t dxb_gdrive_list_children(dxb_gdrive_client_t *gd,
                                          const char *parent_id,
                                          dxb_gdrive_entry_t *entries,
                                          size_t max_entries,
                                          size_t *count_out);

/* Default HTTPS/1.1 transport adapter over dxb_tls_client_t (zero malloc). */
int dxb_https_over_tls_request(void *tls_client_ptr,
                               const dxb_https_req_t *req,
                               dxb_https_resp_t *resp);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_GDRIVE_CLIENT_H */
