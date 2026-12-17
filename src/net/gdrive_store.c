#include "gdrive_store.h"
#include "../util/mem.h"

static bool is_safe_filename(const char *name) {
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; name[i] != '\0'; i++) {
        char c = name[i];
        if (c == '\\' || c == '/' || c == ':') {
            return false;
        }
        if (c == '.' && name[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

bool dxb_gdrive_resolve_launch_path(const char *launch_path,
                                    const char *filename,
                                    char *out,
                                    size_t out_cap) {
    if (out == NULL || out_cap < 16u || !is_safe_filename(filename)) {
        return false;
    }

    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out, out_cap);

    size_t last_sep = 0u;
    bool   has_sep  = false;
    if (launch_path != NULL && launch_path[0] != '\0') {
        for (size_t i = 0u; launch_path[i] != '\0'; i++) {
            if (launch_path[i] == '\\') {
                last_sep = i;
                has_sep  = true;
            }
        }
    }

    if (has_sep) {
        dxb_sb_putn(&sb, launch_path, last_sep + 1u);
    } else {
        dxb_sb_puts(&sb, "\\??\\D:\\");
    }
    dxb_sb_puts(&sb, filename);
    return !sb.truncated && sb.len > 0u;
}

/* Minimal JSON string extractor for {"key":"value",...}. */
static bool json_extract_string_field(const char *json, size_t json_len,
                                      const char *key,
                                      char *out, size_t out_cap) {
    if (json == NULL || key == NULL || out == NULL || out_cap == 0u) {
        return false;
    }
    size_t klen = dxb_strlen(key);
    for (size_t i = 0u; i + klen + 2u < json_len; i++) {
        if (json[i] != '"') {
            continue;
        }
        if (i + 1u + klen >= json_len || json[i + 1u + klen] != '"') {
            continue;
        }
        if (dxb_memcmp(json + i + 1u, key, klen) != 0) {
            continue;
        }
        size_t pos = i + klen + 2u;
        while (pos < json_len && (json[pos] == ' ' || json[pos] == '\t' ||
                                  json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos >= json_len || json[pos] != ':') {
            continue;
        }
        pos++;
        while (pos < json_len && (json[pos] == ' ' || json[pos] == '\t' ||
                                  json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos >= json_len || json[pos] != '"') {
            return false;
        }
        pos++;
        size_t w = 0u;
        while (pos < json_len && json[pos] != '"') {
            char c = json[pos++];
            if (c == '\\') {
                if (pos >= json_len) {
                    return false;
                }
                char esc = json[pos++];
                switch (esc) {
                    case '"':  c = '"';  break;
                    case '\\': c = '\\'; break;
                    case '/':  c = '/';  break;
                    case 'n':  c = '\n'; break;
                    case 'r':  c = '\r'; break;
                    case 't':  c = '\t'; break;
                    default:   c = esc;  break;
                }
            }
            if (w + 1u >= out_cap) {
                return false;
            }
            out[w++] = c;
        }
        if (pos >= json_len || json[pos] != '"') {
            return false;
        }
        out[w] = '\0';
        return true;
    }
    return false;
}

size_t dxb_gdrive_oauth_serialize_json(const dxb_gdrive_creds_t *creds,
                                       char *out_buf,
                                       size_t out_cap) {
    if (creds == NULL || out_buf == NULL || out_cap < 32u ||
        creds->client_id[0] == '\0') {
        return 0u;
    }
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    dxb_sb_puts(&sb, "{\"client_id\":\"");
    dxb_sb_put_json_escaped(&sb, creds->client_id);
    dxb_sb_puts(&sb, "\",\"client_secret\":\"");
    dxb_sb_put_json_escaped(&sb, creds->client_secret);
    dxb_sb_puts(&sb, "\"}\n");
    return sb.truncated ? 0u : sb.len;
}

bool dxb_gdrive_oauth_parse_json(const char *json,
                                 size_t json_len,
                                 dxb_gdrive_creds_t *creds) {
    if (json == NULL || json_len == 0u || creds == NULL) {
        return false;
    }
    dxb_gdrive_creds_t tmp;
    dxb_memset(&tmp, 0, sizeof(tmp));

    if (!json_extract_string_field(json, json_len, "client_id",
                                   tmp.client_id, sizeof(tmp.client_id)) ||
        tmp.client_id[0] == '\0') {
        return false;
    }
    /* client_secret is optional for TV / limited-input OAuth clients. */
    (void)json_extract_string_field(json, json_len, "client_secret",
                                    tmp.client_secret, sizeof(tmp.client_secret));

    *creds = tmp;
    return true;
}

/* --- Xbox kernel file I/O (NtOpenFile / NtCreateFile / NtReadFile / NtWriteFile) --- */

#if !defined(DXB_HOST_TEST) && !defined(__linux__) && !defined(_WIN32) && !defined(__APPLE__)
#include "../boot/xbox_krnl.h"

static const char *xbox_effective_launch_path(const char *launch_path) {
    if (launch_path != NULL && launch_path[0] != '\0') {
        return launch_path;
    }
    if (dxb_kernel_thunks.XeImageFileName != NULL &&
        dxb_kernel_thunks.XeImageFileName->Buffer != NULL &&
        dxb_kernel_thunks.XeImageFileName->Length > 0u) {
        return dxb_kernel_thunks.XeImageFileName->Buffer;
    }
    return NULL;
}

static int xbox_krnl_read_file(void *user, const char *path,
                               uint8_t *buf, size_t cap, size_t *out_len) {
    (void)user;
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (path == NULL || buf == NULL || cap == 0u ||
        dxb_kernel_thunks.NtOpenFile == NULL ||
        dxb_kernel_thunks.NtReadFile == NULL ||
        dxb_kernel_thunks.NtClose == NULL) {
        return -1;
    }

    char path_copy[DXB_GDRIVE_PATH_MAX];
    size_t plen = dxb_strlen(path);
    if (plen == 0u || plen >= sizeof(path_copy)) {
        return -1;
    }
    dxb_memcpy(path_copy, path, plen + 1u);

    XBOX_ANSI_STRING astr;
    astr.Length        = (USHORT)plen;
    astr.MaximumLength = (USHORT)(plen + 1u);
    astr.Buffer        = path_copy;

    XBOX_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = NULL;
    oa.ObjectName    = &astr;
    oa.Attributes    = OBJ_CASE_INSENSITIVE;

    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    HANDLE h = NULL;

    NTSTATUS st = dxb_kernel_thunks.NtOpenFile(
        &h,
        FILE_READ_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (st != STATUS_SUCCESS || h == NULL) {
        return -1;
    }

    dxb_memset(&iosb, 0, sizeof(iosb));
    int64_t off = 0;
    st = dxb_kernel_thunks.NtReadFile(
        h, NULL, NULL, NULL, &iosb, buf, (ULONG)cap, &off);
    dxb_kernel_thunks.NtClose(h);

    if (st != STATUS_SUCCESS || iosb.Information == 0u) {
        return -1;
    }
    if (out_len != NULL) {
        *out_len = (size_t)iosb.Information;
    }
    return 0;
}

static int xbox_krnl_write_file(void *user, const char *path,
                                const uint8_t *buf, size_t len) {
    (void)user;
    if (path == NULL || buf == NULL || len == 0u ||
        dxb_kernel_thunks.NtCreateFile == NULL ||
        dxb_kernel_thunks.NtWriteFile == NULL ||
        dxb_kernel_thunks.NtClose == NULL) {
        return -1;
    }

    char path_copy[DXB_GDRIVE_PATH_MAX];
    size_t plen = dxb_strlen(path);
    if (plen == 0u || plen >= sizeof(path_copy)) {
        return -1;
    }
    dxb_memcpy(path_copy, path, plen + 1u);

    XBOX_ANSI_STRING astr;
    astr.Length        = (USHORT)plen;
    astr.MaximumLength = (USHORT)(plen + 1u);
    astr.Buffer        = path_copy;

    XBOX_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = NULL;
    oa.ObjectName    = &astr;
    oa.Attributes    = OBJ_CASE_INSENSITIVE;

    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    HANDLE h = NULL;

    NTSTATUS st = dxb_kernel_thunks.NtCreateFile(
        &h,
        GENERIC_WRITE | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ,
        FILE_OVERWRITE_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (st != STATUS_SUCCESS || h == NULL) {
        return -1;
    }

    dxb_memset(&iosb, 0, sizeof(iosb));
    int64_t off = 0;
    st = dxb_kernel_thunks.NtWriteFile(
        h, NULL, NULL, NULL, &iosb, buf, (ULONG)len, &off);
    dxb_kernel_thunks.NtClose(h);

    return (st == STATUS_SUCCESS && iosb.Information == (ULONG)len) ? 0 : -1;
}

static const dxb_file_io_ops_t g_xbox_file_io = {
    xbox_krnl_read_file,
    xbox_krnl_write_file
};

#else

static const char *xbox_effective_launch_path(const char *launch_path) {
    return launch_path;
}

static int host_stub_read(void *user, const char *path,
                          uint8_t *buf, size_t cap, size_t *out_len) {
    (void)user; (void)path; (void)buf; (void)cap;
    if (out_len != NULL) *out_len = 0u;
    return -1;
}

static int host_stub_write(void *user, const char *path,
                           const uint8_t *buf, size_t len) {
    (void)user; (void)path; (void)buf; (void)len;
    return -1;
}

static const dxb_file_io_ops_t g_xbox_file_io = {
    host_stub_read,
    host_stub_write
};

#endif

static const dxb_file_io_ops_t *select_io(const dxb_file_io_ops_t *io) {
    return (io != NULL) ? io : &g_xbox_file_io;
}

bool dxb_gdrive_store_load_oauth(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 dxb_gdrive_creds_t *creds_out) {
    if (creds_out == NULL) {
        return false;
    }
    const dxb_file_io_ops_t *ops = select_io(io);
    if (ops->read_file == NULL) {
        return false;
    }
    char full_path[DXB_GDRIVE_PATH_MAX];
    if (!dxb_gdrive_resolve_launch_path(xbox_effective_launch_path(launch_path),
                                        DXB_GDRIVE_OAUTH_FILENAME,
                                        full_path, sizeof(full_path))) {
        return false;
    }
    uint8_t buf[DXB_GDRIVE_FILE_IO_MAX];
    size_t got = 0u;
    if (ops->read_file(io_user, full_path, buf, sizeof(buf) - 1u, &got) != 0 || got == 0u) {
        return false;
    }
    buf[got] = '\0';
    return dxb_gdrive_oauth_parse_json((const char *)buf, got, creds_out);
}

bool dxb_gdrive_store_save_oauth(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 const dxb_gdrive_creds_t *creds) {
    if (creds == NULL) {
        return false;
    }
    const dxb_file_io_ops_t *ops = select_io(io);
    if (ops->write_file == NULL) {
        return false;
    }
    char full_path[DXB_GDRIVE_PATH_MAX];
    if (!dxb_gdrive_resolve_launch_path(xbox_effective_launch_path(launch_path),
                                        DXB_GDRIVE_OAUTH_FILENAME,
                                        full_path, sizeof(full_path))) {
        return false;
    }
    char json[DXB_GDRIVE_FILE_IO_MAX];
    size_t n = dxb_gdrive_oauth_serialize_json(creds, json, sizeof(json));
    if (n == 0u) {
        return false;
    }
    return ops->write_file(io_user, full_path, (const uint8_t *)json, n) == 0;
}

bool dxb_gdrive_store_load_token(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 dxb_gdrive_oauth_t *oauth_out) {
    if (oauth_out == NULL) {
        return false;
    }
    const dxb_file_io_ops_t *ops = select_io(io);
    if (ops->read_file == NULL) {
        return false;
    }
    char full_path[DXB_GDRIVE_PATH_MAX];
    if (!dxb_gdrive_resolve_launch_path(xbox_effective_launch_path(launch_path),
                                        DXB_GDRIVE_TOKEN_FILENAME,
                                        full_path, sizeof(full_path))) {
        return false;
    }
    uint8_t buf[DXB_GDRIVE_FILE_IO_MAX];
    size_t got = 0u;
    if (ops->read_file(io_user, full_path, buf, sizeof(buf) - 1u, &got) != 0 || got == 0u) {
        return false;
    }
    buf[got] = '\0';
    return dxb_gdrive_token_parse_json((const char *)buf, got, oauth_out);
}

bool dxb_gdrive_store_save_token(const char *launch_path,
                                 const dxb_file_io_ops_t *io,
                                 void *io_user,
                                 const dxb_gdrive_oauth_t *oauth) {
    if (oauth == NULL) {
        return false;
    }
    const dxb_file_io_ops_t *ops = select_io(io);
    if (ops->write_file == NULL) {
        return false;
    }
    char full_path[DXB_GDRIVE_PATH_MAX];
    if (!dxb_gdrive_resolve_launch_path(xbox_effective_launch_path(launch_path),
                                        DXB_GDRIVE_TOKEN_FILENAME,
                                        full_path, sizeof(full_path))) {
        return false;
    }
    char json[DXB_GDRIVE_FILE_IO_MAX];
    size_t n = dxb_gdrive_token_serialize_json(oauth, json, sizeof(json));
    if (n == 0u) {
        return false;
    }
    return ops->write_file(io_user, full_path, (const uint8_t *)json, n) == 0;
}
