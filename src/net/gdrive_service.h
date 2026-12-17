#ifndef DUSTYXBCLONER_NET_GDRIVE_SERVICE_H
#define DUSTYXBCLONER_NET_GDRIVE_SERVICE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "gdrive_client.h"
#include "gdrive_store.h"
#include "tls_client.h"
#include "tls_bearssl.h"
#include "../boot/handoff.h"
#include "../format/oxb_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Live Google Drive Session & Sparse LZ4 Backup Orchestrator
 *
 * Manages OAuth2 credentials, Device Flow polling, quota checks, deduplicated
 * sparse LZ4 block uploads to DustyXBCloner/consoles/<id>/blobs/ +
 * checkpoints/<ts>/manifest.json, and live MB/s throughput tracking.
 *
 * Zero dynamic allocation (64 MB stock Xbox safe; ~192 KiB static footprint).
 */

typedef enum {
    DXB_GD_SVC_UNCONFIGURED = 0,
    DXB_GD_SVC_NEED_SIGNIN,
    DXB_GD_SVC_PENDING,
    DXB_GD_SVC_AUTHORIZED,
    DXB_GD_SVC_BACKING_UP,
    DXB_GD_SVC_DONE,
    DXB_GD_SVC_ERROR
} dxb_gdrive_svc_state_t;

typedef struct dxb_gdrive_service dxb_gdrive_service_t;

typedef void (*dxb_gdrive_progress_fn)(const dxb_gdrive_service_t *svc, void *user);

struct dxb_gdrive_service {
    dxb_gdrive_svc_state_t      state;
    const oxos_handoff_block_t *handoff;
    dxb_gdrive_client_t         client;
    dxb_tls_client_t            tls;
    dxb_bearssl_ctx_t           bearssl;
    const dxb_file_io_ops_t    *io_ops;
    void                       *io_user;
    uint32_t                  (*now_ms_fn)(void);
    dxb_gdrive_quota_t          quota;
    bool                        has_quota;
    char                        console_id[DXB_GDRIVE_CONSOLE_ID_MAX];
    char                        last_error[128];
    char                        active_partition_label[16];
    uint32_t                    backup_part_index;
    uint64_t                    backup_bytes_done;
    uint64_t                    backup_bytes_total;
    uint64_t                    backup_blocks_total;
    uint64_t                    backup_blocks_uploaded;
    uint64_t                    backup_blocks_deduped;
    uint64_t                    backup_blocks_zero;
    uint32_t                    backup_start_ms;
    uint32_t                    backup_elapsed_ms;
    uint32_t                    mb_per_sec_x100; /* fixed-point MB/s * 100 */
    uint32_t                    last_poll_ms;
    bool                        backup_requested;
    uint32_t                    requested_part_index;
    bool                        ui_dirty;
    /* Static block-streaming work buffers (~145 KiB total, zero malloc). */
    uint8_t                     raw_block[OXC_BLOCK_SIZE];
    uint8_t                     enc_block[OXC_BLOCK_SIZE + 512u];
    oxb_lz4_scratch_t           lz4_scratch;
};

#ifdef __cplusplus
static_assert(sizeof(dxb_gdrive_service_t) <= (256u * 1024u),
              "dxb_gdrive_service_t must stay well within 1 MiB static TLS/net budget");
#else
_Static_assert(sizeof(dxb_gdrive_service_t) <= (256u * 1024u),
               "dxb_gdrive_service_t must stay well within 1 MiB static TLS/net budget");
#endif

const char *dxb_gdrive_svc_state_name(dxb_gdrive_svc_state_t st);

/* Pure integer throughput calculation: returns (MB/s * 100), zero 64-bit div. */
uint32_t dxb_calc_mb_per_sec_x100(uint64_t bytes, uint32_t elapsed_ms);

/* Format fixed-point MB/s*100 into e.g. "4.25" inside out_buf. */
size_t dxb_format_mb_per_sec(uint32_t mb_per_sec_x100, char *out_buf, size_t out_cap);

/* Initialize service, wire TLS/HTTPS transport, and load oauth.json / token.json. */
void dxb_gdrive_svc_init(dxb_gdrive_service_t *svc,
                         const oxos_handoff_block_t *handoff,
                         const dxb_tls_sock_ops_t *sock_ops,
                         void *sock_user,
                         const dxb_https_ops_t *https_override,
                         void *https_user,
                         const dxb_file_io_ops_t *io_override,
                         void *io_user,
                         uint32_t (*now_ms_fn)(void));

/* POST /api/v1/gdrive/oauth handler: validate, persist oauth.json, init client. */
bool dxb_gdrive_svc_set_oauth(dxb_gdrive_service_t *svc,
                              const char *json,
                              size_t json_len);

/* POST /api/v1/gdrive/signin handler: start OAuth 2.0 Device Flow. */
bool dxb_gdrive_svc_start_signin(dxb_gdrive_service_t *svc);

/* Periodic cooperative poll for pending Device Flow authorization. */
bool dxb_gdrive_svc_poll_auth(dxb_gdrive_service_t *svc);

/* Queue a partition backup (for asynchronous execution in main loop). */
bool dxb_gdrive_svc_request_backup(dxb_gdrive_service_t *svc, uint32_t partition_index);

/* Execute sparse LZ4 deduplicated backup of partition_index to Google Drive. */
bool dxb_gdrive_svc_run_backup(dxb_gdrive_service_t *svc,
                               uint32_t partition_index,
                               const char *checkpoint_timestamp,
                               oxb_read_at_fn read_at,
                               void *read_user,
                               dxb_gdrive_progress_fn on_progress,
                               void *progress_user);

/* Serialize live GET /api/v1/gdrive/status JSON payload. */
size_t dxb_gdrive_svc_status_json(const dxb_gdrive_service_t *svc,
                                  char *out_buf,
                                  size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_GDRIVE_SERVICE_H */
