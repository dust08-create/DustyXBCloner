#ifndef DUSTYXBCLONER_NET_GDRIVE_CLIENT_H
#define DUSTYXBCLONER_NET_GDRIVE_CLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "tls_client.h"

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
    DXB_GDRIVE_ERR_ALIGN    = -8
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

/* Default HTTPS/1.1 transport adapter over dxb_tls_client_t (zero malloc). */
int dxb_https_over_tls_request(void *tls_client_ptr,
                               const dxb_https_req_t *req,
                               dxb_https_resp_t *resp);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_GDRIVE_CLIENT_H */
