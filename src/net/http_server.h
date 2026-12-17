#ifndef DUSTYXBCLONER_NET_HTTP_SERVER_H
#define DUSTYXBCLONER_NET_HTTP_SERVER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../boot/handoff.h"
typedef struct dxb_gdrive_service dxb_gdrive_service_t;

#ifdef __cplusplus
extern "C" {
#endif

#define DXB_HTTP_PORT           80u
#define DXB_MDNS_HOSTNAME       "DustyXBCloner"
#define DXB_HTTP_METHOD_MAX     16u
#define DXB_HTTP_PATH_MAX       192u
#define DXB_HTTP_QUERY_MAX      192u

typedef struct {
    char     method[DXB_HTTP_METHOD_MAX];
    char     path[DXB_HTTP_PATH_MAX];
    char     query[DXB_HTTP_QUERY_MAX];
    bool     has_range;
    bool     range_invalid;
    uint64_t range_start;
    uint64_t range_end; /* UINT64_MAX if open-ended (bytes=N-) */
    size_t   content_length;
    const char *body;
    size_t   body_len;
} dxb_http_request_t;

typedef enum {
    DXB_HTTP_BODY_NONE = 0,
    DXB_HTTP_BODY_STATIC,       /* Static/generated buffer in response.body_buf */
    DXB_HTTP_BODY_EEPROM,       /* Raw 256-byte EEPROM from handoff block */
    DXB_HTTP_BODY_PARTITION     /* Stream raw partition bytes from partition_index */
} dxb_http_body_kind_t;

typedef struct {
    int                  status_code;
    const char          *status_text;
    const char          *content_type;
    const char          *extra_headers;
    dxb_http_body_kind_t body_kind;
    const uint8_t       *body_ptr;
    size_t               body_len;
    uint32_t             partition_index;
    uint64_t             stream_offset;
    uint64_t             stream_length;
    uint64_t             total_length;
} dxb_http_response_t;

typedef struct {
    const oxos_handoff_block_t *handoff;
    const char                 *ip_str;
    bool                        restore_unlocked;
    dxb_gdrive_service_t       *gdrive;
} dxb_http_context_t;

/*
 * Parse raw HTTP/1.1 request headers into `req`.
 * Returns true on valid request line (METHOD TARGET HTTP/1.x).
 */
bool dxb_http_parse_request(const char *raw, size_t raw_len, dxb_http_request_t *req);

/*
 * Route a parsed HTTP/1.1 request and populate `resp`.
 * `scratch_buf` is used for generated JSON payloads (no dynamic heap).
 */
void dxb_http_route(const dxb_http_context_t *ctx,
                    const dxb_http_request_t *req,
                    dxb_http_response_t *resp,
                    char *scratch_buf,
                    size_t scratch_cap);

/*
 * Format the HTTP/1.1 response header block (ending with \r\n\r\n) into `out_buf`.
 * Returns bytes written.
 */
size_t dxb_http_format_headers(const dxb_http_response_t *resp,
                               char *out_buf,
                               size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_HTTP_SERVER_H */
