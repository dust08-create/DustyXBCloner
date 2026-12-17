#include "gdrive_service.h"
#include "../util/mem.h"

/* 64-bit / 32-bit binary long division without libgcc (__udivdi3). */
static uint64_t svc_u64_div_u32(uint64_t num, uint32_t den) {
    if (den == 0u) {
        return 0u;
    }
    uint64_t q = 0u;
    uint64_t r = 0u;
    for (int bit = 63; bit >= 0; bit--) {
        r = (r << 1) | ((num >> (unsigned)bit) & 1u);
        if (r >= (uint64_t)den) {
            r -= (uint64_t)den;
            q |= (1ULL << (unsigned)bit);
        }
    }
    return q;
}

static uint32_t svc_now_ms(const dxb_gdrive_service_t *svc) {
    if (svc != NULL && svc->now_ms_fn != NULL) {
        return svc->now_ms_fn();
    }
    return 0u;
}

static void svc_set_error(dxb_gdrive_service_t *svc, const char *msg) {
    svc->state = DXB_GD_SVC_ERROR;
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, svc->last_error, sizeof(svc->last_error));
    dxb_sb_puts(&sb, msg != NULL ? msg : "unknown_error");
    svc->ui_dirty = true;
}

static void bytes_to_hex_lower(const uint8_t *in, size_t n, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0u; i < n; i++) {
        out[i * 2u]      = hex[(in[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = hex[in[i] & 0x0Fu];
    }
    out[n * 2u] = '\0';
}

const char *dxb_gdrive_svc_state_name(dxb_gdrive_svc_state_t st) {
    switch (st) {
        case DXB_GD_SVC_UNCONFIGURED: return "unconfigured";
        case DXB_GD_SVC_NEED_SIGNIN:  return "need_signin";
        case DXB_GD_SVC_PENDING:      return "pending";
        case DXB_GD_SVC_AUTHORIZED:   return "authorized";
        case DXB_GD_SVC_BACKING_UP:   return "backing_up";
        case DXB_GD_SVC_DONE:         return "done";
        case DXB_GD_SVC_ERROR:        return "error";
        default:                      return "error";
    }
}

uint32_t dxb_calc_mb_per_sec_x100(uint64_t bytes, uint32_t elapsed_ms) {
    if (bytes == 0u || elapsed_ms == 0u) {
        return 0u;
    }
    /*
     * MB/s * 100 = (bytes * 100000) / (elapsed_ms * 1048576)
     *            = ((bytes * 100000) >> 20) / elapsed_ms
     * Avoid overflow for huge byte counts by pre-shifting when bytes >= 1 TiB.
     */
    uint64_t scaled;
    if (bytes > (1ULL << 40)) {
        scaled = (bytes >> 20) * 100000ULL;
    } else {
        scaled = (bytes * 100000ULL) >> 20;
    }
    uint64_t rate = svc_u64_div_u32(scaled, elapsed_ms);
    if (rate > 999999ULL) {
        rate = 999999ULL;
    }
    return (uint32_t)rate;
}

size_t dxb_format_mb_per_sec(uint32_t mb_per_sec_x100, char *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0u) {
        return 0u;
    }
    uint32_t whole = mb_per_sec_x100 / 100u;
    uint32_t frac  = mb_per_sec_x100 % 100u;
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    dxb_sb_put_u64(&sb, whole);
    dxb_sb_putc(&sb, '.');
    dxb_sb_putc(&sb, (char)('0' + (frac / 10u)));
    dxb_sb_putc(&sb, (char)('0' + (frac % 10u)));
    return sb.len;
}

static const dxb_https_ops_t g_default_tls_https_ops = {
    dxb_https_over_tls_request
};

void dxb_gdrive_svc_init(dxb_gdrive_service_t *svc,
                         const oxos_handoff_block_t *handoff,
                         const dxb_tls_sock_ops_t *sock_ops,
                         void *sock_user,
                         const dxb_https_ops_t *https_override,
                         void *https_user,
                         const dxb_file_io_ops_t *io_override,
                         void *io_user,
                         uint32_t (*now_ms_fn)(void)) {
    if (svc == NULL) {
        return;
    }
    dxb_memset(svc, 0, sizeof(*svc));
    svc->handoff   = handoff;
    svc->io_ops    = io_override;
    svc->io_user   = io_user;
    svc->now_ms_fn = now_ms_fn;
    svc->state     = DXB_GD_SVC_UNCONFIGURED;

    const uint8_t *eeprom = (handoff != NULL) ? handoff->eeprom : NULL;
    dxb_bearssl_init(&svc->bearssl, eeprom, eeprom != NULL ? OXOS_EEPROM_SIZE : 0u);
    dxb_tls_init(&svc->tls, sock_ops, sock_user, dxb_tls_bearssl_ops(), &svc->bearssl);

    if (handoff != NULL) {
        (void)dxb_gdrive_console_id(handoff->eeprom, OXOS_EEPROM_SIZE,
                                    svc->console_id, sizeof(svc->console_id));
    }

    const dxb_https_ops_t *https_ops = (https_override != NULL)
                                           ? https_override
                                           : &g_default_tls_https_ops;
    void *h_user = (https_override != NULL) ? https_user : &svc->tls;

    const char *launch_path = (handoff != NULL) ? handoff->launch_path : NULL;
    dxb_gdrive_creds_t creds;
    dxb_memset(&creds, 0, sizeof(creds));
    if (dxb_gdrive_store_load_oauth(launch_path, io_override, io_user, &creds)) {
        dxb_gdrive_init(&svc->client, https_ops, h_user,
                        creds.client_id,
                        creds.client_secret[0] != '\0' ? creds.client_secret : NULL);
        svc->state = DXB_GD_SVC_NEED_SIGNIN;

        dxb_gdrive_oauth_t tok;
        dxb_memset(&tok, 0, sizeof(tok));
        if (dxb_gdrive_store_load_token(launch_path, io_override, io_user, &tok) &&
            (tok.refresh_token[0] != '\0' || tok.access_token[0] != '\0')) {
            svc->client.oauth = tok;
            svc->state        = DXB_GD_SVC_AUTHORIZED;
        }
    } else {
        dxb_gdrive_init(&svc->client, https_ops, h_user, "", NULL);
    }
}

bool dxb_gdrive_svc_set_oauth(dxb_gdrive_service_t *svc,
                              const char *json,
                              size_t json_len) {
    if (svc == NULL || json == NULL || json_len == 0u) {
        return false;
    }
    dxb_gdrive_creds_t creds;
    if (!dxb_gdrive_oauth_parse_json(json, json_len, &creds)) {
        svc_set_error(svc, "invalid_oauth_json");
        return false;
    }

    const char *launch_path = (svc->handoff != NULL) ? svc->handoff->launch_path : NULL;
    if (svc->io_ops != NULL) {
        if (!dxb_gdrive_store_save_oauth(launch_path, svc->io_ops, svc->io_user, &creds)) {
            svc_set_error(svc, "oauth_save_failed");
            return false;
        }
    } else {
        /* Best-effort persist on Xbox launch dir (non-fatal if media is read-only). */
        (void)dxb_gdrive_store_save_oauth(launch_path, NULL, NULL, &creds);
    }

    dxb_https_ops_t saved_https = svc->client.https;
    void           *saved_user  = svc->client.https_user;
    dxb_gdrive_init(&svc->client, &saved_https, saved_user,
                    creds.client_id,
                    creds.client_secret[0] != '\0' ? creds.client_secret : NULL);
    svc->last_error[0] = '\0';
    svc->state         = DXB_GD_SVC_NEED_SIGNIN;
    svc->ui_dirty      = true;
    return true;
}

bool dxb_gdrive_svc_start_signin(dxb_gdrive_service_t *svc) {
    if (svc == NULL || svc->client.creds.client_id[0] == '\0') {
        if (svc != NULL) {
            svc_set_error(svc, "oauth_not_configured");
        }
        return false;
    }
    dxb_gdrive_err_t err = dxb_gdrive_device_start(&svc->client);
    if (err != DXB_GDRIVE_OK) {
        svc->state = DXB_GD_SVC_ERROR;
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, svc->last_error, sizeof(svc->last_error));
        dxb_sb_puts(&sb, "device_start_failed err=");
        dxb_sb_put_i32(&sb, (int32_t)err);
        dxb_sb_puts(&sb, " br=");
        dxb_sb_put_i32(&sb, (int32_t)svc->bearssl.last_br_error);
        svc->ui_dirty = true;
        return false;
    }
    svc->state         = DXB_GD_SVC_PENDING;
    svc->last_error[0] = '\0';
    svc->last_poll_ms  = svc_now_ms(svc);
    svc->ui_dirty      = true;
    return true;
}

bool dxb_gdrive_svc_poll_auth(dxb_gdrive_service_t *svc) {
    if (svc == NULL || svc->state != DXB_GD_SVC_PENDING) {
        return false;
    }
    uint32_t now      = svc_now_ms(svc);
    uint32_t interval = svc->client.oauth.poll_interval_sec;
    if (interval == 0u) {
        interval = 5u;
    }
    if (svc->now_ms_fn != NULL && (now - svc->last_poll_ms) < interval * 1000u) {
        return false;
    }
    svc->last_poll_ms = now;

    dxb_gdrive_err_t err = dxb_gdrive_device_poll(&svc->client);
    if (err == DXB_GDRIVE_OK) {
        const char *launch_path = (svc->handoff != NULL) ? svc->handoff->launch_path : NULL;
        (void)dxb_gdrive_store_save_token(launch_path, svc->io_ops, svc->io_user,
                                          &svc->client.oauth);
        svc->state         = DXB_GD_SVC_AUTHORIZED;
        svc->last_error[0] = '\0';
        svc->ui_dirty      = true;
        return true;
    }
    if (err == DXB_GDRIVE_PENDING) {
        return false;
    }
    if (err == DXB_GDRIVE_ERR_EXPIRED) {
        svc_set_error(svc, "device_code_expired");
    } else if (err == DXB_GDRIVE_ERR_DENIED) {
        svc_set_error(svc, "access_denied");
    } else {
        svc_set_error(svc, "device_poll_failed");
    }
    return true;
}

bool dxb_gdrive_svc_request_backup(dxb_gdrive_service_t *svc, uint32_t partition_index) {
    if (svc == NULL || svc->handoff == NULL || partition_index >= OXOS_MAX_PARTITIONS) {
        return false;
    }
    if (svc->state != DXB_GD_SVC_AUTHORIZED && svc->state != DXB_GD_SVC_DONE &&
        svc->state != DXB_GD_SVC_ERROR) {
        return false;
    }
    if (svc->client.oauth.access_token[0] == '\0' &&
        svc->client.oauth.refresh_token[0] == '\0') {
        return false;
    }
    const oxos_partition_entry_t *pe = &svc->handoff->partitions[partition_index];
    if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u || pe->length_bytes == 0u) {
        return false;
    }
    svc->requested_part_index = partition_index;
    svc->backup_requested     = true;
    svc->backup_part_index    = partition_index;
    svc->backup_bytes_done    = 0u;
    svc->backup_bytes_total   = pe->length_bytes;
    svc->backup_blocks_total  = 0u;
    svc->backup_blocks_uploaded = 0u;
    svc->backup_blocks_deduped  = 0u;
    svc->backup_blocks_zero     = 0u;
    svc->mb_per_sec_x100      = 0u;
    svc->last_error[0]        = '\0';
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, svc->active_partition_label, sizeof(svc->active_partition_label));
    dxb_sb_puts(&sb, oxos_partition_label(partition_index));
    svc->state    = DXB_GD_SVC_BACKING_UP;
    svc->ui_dirty = true;
    return true;
}

static size_t format_checkpoint_manifest_json(const dxb_gdrive_service_t *svc,
                                              uint32_t part_index,
                                              uint64_t part_len,
                                              const char *timestamp,
                                              char *out_buf,
                                              size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    dxb_sb_puts(&sb, "{\"format\":\"oxb-v1\",\"console_id\":\"");
    dxb_sb_put_json_escaped(&sb, svc->console_id);
    dxb_sb_puts(&sb, "\",\"timestamp\":\"");
    dxb_sb_put_json_escaped(&sb, timestamp);
    dxb_sb_puts(&sb, "\",\"partitions\":[{\"index\":");
    dxb_sb_put_u64(&sb, part_index);
    dxb_sb_puts(&sb, ",\"label\":\"");
    dxb_sb_put_json_escaped(&sb, oxos_partition_label(part_index));
    dxb_sb_puts(&sb, "\",\"length_bytes\":");
    dxb_sb_put_u64(&sb, part_len);
    dxb_sb_puts(&sb, "}],\"total_bytes\":");
    dxb_sb_put_u64(&sb, part_len);
    dxb_sb_puts(&sb, ",\"blocks_total\":");
    dxb_sb_put_u64(&sb, svc->backup_blocks_total);
    dxb_sb_puts(&sb, ",\"blocks_uploaded\":");
    dxb_sb_put_u64(&sb, svc->backup_blocks_uploaded);
    dxb_sb_puts(&sb, ",\"blocks_deduped\":");
    dxb_sb_put_u64(&sb, svc->backup_blocks_deduped);
    dxb_sb_puts(&sb, ",\"blocks_zero\":");
    dxb_sb_put_u64(&sb, svc->backup_blocks_zero);
    dxb_sb_puts(&sb, "}\n");
    return sb.truncated ? 0u : sb.len;
}

bool dxb_gdrive_svc_run_backup(dxb_gdrive_service_t *svc,
                               uint32_t partition_index,
                               const char *checkpoint_timestamp,
                               oxb_read_at_fn read_at,
                               void *read_user,
                               dxb_gdrive_progress_fn on_progress,
                               void *progress_user) {
    if (svc == NULL || svc->handoff == NULL || read_at == NULL ||
        partition_index >= OXOS_MAX_PARTITIONS) {
        return false;
    }
    const oxos_partition_entry_t *pe = &svc->handoff->partitions[partition_index];
    if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u || pe->length_bytes == 0u) {
        svc_set_error(svc, "partition_not_found");
        return false;
    }

    svc->backup_requested       = false;
    svc->state                  = DXB_GD_SVC_BACKING_UP;
    svc->backup_part_index      = partition_index;
    svc->backup_bytes_done      = 0u;
    svc->backup_bytes_total     = pe->length_bytes;
    svc->backup_blocks_total    = 0u;
    svc->backup_blocks_uploaded = 0u;
    svc->backup_blocks_deduped  = 0u;
    svc->backup_blocks_zero     = 0u;
    svc->backup_start_ms        = svc_now_ms(svc);
    svc->backup_elapsed_ms      = 0u;
    svc->mb_per_sec_x100        = 0u;
    svc->last_error[0]          = '\0';

    dxb_strbuf_t lsb;
    dxb_sb_init(&lsb, svc->active_partition_label, sizeof(svc->active_partition_label));
    dxb_sb_puts(&lsb, oxos_partition_label(partition_index));

    /* Refresh access token if needed. */
    if (svc->client.oauth.access_token[0] == '\0' &&
        svc->client.oauth.refresh_token[0] != '\0') {
        if (dxb_gdrive_refresh_token(&svc->client) != DXB_GDRIVE_OK) {
            svc_set_error(svc, "token_refresh_failed");
            return false;
        }
    }

    /* 1. Quota pre-check. */
    dxb_gdrive_err_t err = dxb_gdrive_check_quota(&svc->client, pe->length_bytes,
                                                  0u, &svc->quota);
    if (err == DXB_GDRIVE_ERR_QUOTA) {
        svc->has_quota = true;
        svc_set_error(svc, "quota_exceeded");
        return false;
    }
    if (err != DXB_GDRIVE_OK) {
        svc_set_error(svc, "quota_check_failed");
        return false;
    }
    svc->has_quota = true;

    /* 2. Ensure DustyXBCloner/consoles/<id>/blobs/ + checkpoints/<ts>/. */
    if (dxb_gdrive_ensure_root_folder(&svc->client) != DXB_GDRIVE_OK) {
        svc_set_error(svc, "root_folder_failed");
        return false;
    }

    if (svc->console_id[0] == '\0') {
        if (!dxb_gdrive_console_id(svc->handoff->eeprom, OXOS_EEPROM_SIZE,
                                   svc->console_id, sizeof(svc->console_id))) {
            svc_set_error(svc, "console_id_failed");
            return false;
        }
    }

    const char *ts = (checkpoint_timestamp != NULL && checkpoint_timestamp[0] != '\0')
                         ? checkpoint_timestamp
                         : "checkpoint-0001";
    dxb_gdrive_layout_t layout;
    if (dxb_gdrive_ensure_console_layout(&svc->client, svc->console_id, ts, &layout) != DXB_GDRIVE_OK) {
        svc_set_error(svc, "layout_failed");
        return false;
    }

    /* 3. Upload console.json metadata. */
    char krnl_ver[32];
    dxb_strbuf_t ksb;
    dxb_sb_init(&ksb, krnl_ver, sizeof(krnl_ver));
    dxb_sb_put_u64(&ksb, svc->handoff->krnl_major);
    dxb_sb_putc(&ksb, '.');
    dxb_sb_put_u64(&ksb, svc->handoff->krnl_minor);
    dxb_sb_putc(&ksb, '.');
    dxb_sb_put_u64(&ksb, svc->handoff->krnl_build);
    dxb_sb_putc(&ksb, '.');
    dxb_sb_put_u64(&ksb, svc->handoff->krnl_qfe);

    uint32_t ram_mb = (uint32_t)(svc->handoff->ram_total_bytes >> 20);
    if (dxb_gdrive_upload_console_json(&svc->client, layout.console_id_folder,
                                       svc->console_id, ram_mb, krnl_ver,
                                       svc->handoff) != DXB_GDRIVE_OK) {
        svc_set_error(svc, "console_json_failed");
        return false;
    }

    /* 4. Stream 64 KiB sparse LZ4 blocks, deduplicated into blobs/<sha256>.oxc. */
    uint64_t offset = 0u;
    uint64_t blk_seq = 0u;
    while (offset < pe->length_bytes) {
        uint64_t rem = pe->length_bytes - offset;
        uint32_t want = (rem > (uint64_t)OXC_BLOCK_SIZE)
                            ? (uint32_t)OXC_BLOCK_SIZE
                            : (uint32_t)rem;

        if (!read_at(read_user, offset, svc->raw_block, want)) {
            svc_set_error(svc, "partition_read_failed");
            return false;
        }

        svc->backup_blocks_total++;
        if (oxb_block_is_zero(svc->raw_block, want)) {
            svc->backup_blocks_zero++;
        } else {
            uint64_t seg_idx = blk_seq >> 6;
            uint32_t blk_idx = (uint32_t)(blk_seq & 63u);
            uint32_t enc_len = oxb_block_record_encode(
                svc->raw_block, want, seg_idx, blk_idx, true,
                svc->enc_block, (uint32_t)sizeof(svc->enc_block),
                &svc->lz4_scratch);
            if (enc_len == 0u) {
                svc_set_error(svc, "block_encode_failed");
                return false;
            }

            uint8_t digest[OXB_SHA256_DIGEST_SIZE];
            oxb_sha256(svc->enc_block, enc_len, digest);
            char sha_hex[65];
            bytes_to_hex_lower(digest, OXB_SHA256_DIGEST_SIZE, sha_hex);

            bool skipped = false;
            if (dxb_gdrive_upload_blob_if_missing(&svc->client, layout.blobs_id,
                                                  sha_hex, svc->enc_block, enc_len,
                                                  &skipped) != DXB_GDRIVE_OK) {
                svc_set_error(svc, "blob_upload_failed");
                return false;
            }
            if (skipped) {
                svc->backup_blocks_deduped++;
            } else {
                svc->backup_blocks_uploaded++;
            }
        }

        offset += want;
        blk_seq++;
        svc->backup_bytes_done = offset;
        svc->backup_elapsed_ms = svc_now_ms(svc) - svc->backup_start_ms;
        svc->mb_per_sec_x100   = dxb_calc_mb_per_sec_x100(svc->backup_bytes_done,
                                                          svc->backup_elapsed_ms);
        if (on_progress != NULL) {
            on_progress(svc, progress_user);
        }
    }

    /* 5. Upload checkpoints/<ts>/manifest.json. */
    char manifest_buf[1024];
    size_t mlen = format_checkpoint_manifest_json(svc, partition_index, pe->length_bytes,
                                                  ts, manifest_buf, sizeof(manifest_buf));
    if (mlen == 0u) {
        svc_set_error(svc, "manifest_format_failed");
        return false;
    }
    dxb_gdrive_upload_t up;
    if (dxb_gdrive_upload_begin_in_folder(&svc->client, layout.checkpoint_id,
                                          "manifest.json", "application/json",
                                          mlen, &up) != DXB_GDRIVE_OK ||
        dxb_gdrive_upload_chunk(&svc->client, &up, (const uint8_t *)manifest_buf,
                                mlen) != DXB_GDRIVE_OK) {
        svc_set_error(svc, "manifest_upload_failed");
        return false;
    }

    svc->backup_elapsed_ms = svc_now_ms(svc) - svc->backup_start_ms;
    svc->mb_per_sec_x100   = dxb_calc_mb_per_sec_x100(svc->backup_bytes_done,
                                                      svc->backup_elapsed_ms);
    svc->state    = DXB_GD_SVC_DONE;
    svc->ui_dirty = true;
    if (on_progress != NULL) {
        on_progress(svc, progress_user);
    }
    return true;
}

size_t dxb_gdrive_svc_status_json(const dxb_gdrive_service_t *svc,
                                  char *out_buf,
                                  size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);

    dxb_gdrive_svc_state_t st = (svc != NULL) ? svc->state : DXB_GD_SVC_UNCONFIGURED;
    const char *user_code = (svc != NULL) ? svc->client.oauth.user_code : "";
    const char *ver_url   = (svc != NULL) ? svc->client.oauth.verification_url : "";
    const char *cid       = (svc != NULL) ? svc->console_id : "";
    const char *err_str   = (svc != NULL) ? svc->last_error : "";
    const char *part_lbl  = (svc != NULL) ? svc->active_partition_label : "";

    uint64_t done  = (svc != NULL) ? svc->backup_bytes_done : 0u;
    uint64_t total = (svc != NULL) ? svc->backup_bytes_total : 0u;
    uint32_t pct   = 0u;
    if (total > 0u) {
        if (done >= total) {
            pct = 100u;
        } else if (total > 0xFFFFFFFFULL) {
            pct = (uint32_t)svc_u64_div_u32((done >> 10) * 100ULL, (uint32_t)(total >> 10));
        } else {
            pct = (uint32_t)svc_u64_div_u32(done * 100ULL, (uint32_t)total);
        }
    }

    char rate_buf[24];
    dxb_format_mb_per_sec(svc != NULL ? svc->mb_per_sec_x100 : 0u, rate_buf, sizeof(rate_buf));

    dxb_sb_puts(&sb, "{\"state\":\"");
    dxb_sb_puts(&sb, dxb_gdrive_svc_state_name(st));
    dxb_sb_puts(&sb, "\",\"auth_flow\":\"oauth2_device_flow\",\"scope\":\"");
    dxb_sb_puts(&sb, DXB_GDRIVE_SCOPE);
    dxb_sb_puts(&sb, "\",\"tls\":\"BearSSL TLS 1.2 (ChaCha20-Poly1305 / AES-128-GCM)\",\"tls_ready\":");
    dxb_sb_puts(&sb, dxb_tls_bearssl_available() ? "true" : "false");
    dxb_sb_puts(&sb, ",\"console_id\":\"");
    dxb_sb_put_json_escaped(&sb, cid);
    dxb_sb_puts(&sb, "\",\"user_code\":\"");
    dxb_sb_put_json_escaped(&sb, user_code);
    dxb_sb_puts(&sb, "\",\"verification_url\":\"");
    dxb_sb_put_json_escaped(&sb, ver_url);
    dxb_sb_puts(&sb, "\",\"quota\":{\"known\":");
    dxb_sb_puts(&sb, (svc != NULL && svc->has_quota) ? "true" : "false");
    dxb_sb_puts(&sb, ",\"unlimited\":");
    dxb_sb_puts(&sb, (svc != NULL && svc->quota.unlimited) ? "true" : "false");
    dxb_sb_puts(&sb, ",\"limit\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->quota.limit : 0u);
    dxb_sb_puts(&sb, ",\"usage\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->quota.usage : 0u);
    dxb_sb_puts(&sb, ",\"remaining\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->quota.remaining : 0u);
    dxb_sb_puts(&sb, "},\"backup_progress\":{\"partition\":\"");
    dxb_sb_put_json_escaped(&sb, part_lbl);
    dxb_sb_puts(&sb, "\",\"bytes_done\":");
    dxb_sb_put_u64(&sb, done);
    dxb_sb_puts(&sb, ",\"bytes_total\":");
    dxb_sb_put_u64(&sb, total);
    dxb_sb_puts(&sb, ",\"percent\":");
    dxb_sb_put_u64(&sb, pct);
    dxb_sb_puts(&sb, ",\"blocks_total\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->backup_blocks_total : 0u);
    dxb_sb_puts(&sb, ",\"blocks_uploaded\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->backup_blocks_uploaded : 0u);
    dxb_sb_puts(&sb, ",\"blocks_deduped\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->backup_blocks_deduped : 0u);
    dxb_sb_puts(&sb, ",\"blocks_zero\":");
    dxb_sb_put_u64(&sb, svc != NULL ? svc->backup_blocks_zero : 0u);
    dxb_sb_puts(&sb, "},\"mb_per_sec\":");
    dxb_sb_puts(&sb, rate_buf);
    dxb_sb_puts(&sb, ",\"error\":\"");
    dxb_sb_put_json_escaped(&sb, err_str);
    dxb_sb_puts(&sb, "\"}");
    return sb.len;
}
