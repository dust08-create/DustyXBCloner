#ifndef DUSTYXBCLONER_STORAGE_PART_READER_H
#define DUSTYXBCLONER_STORAGE_PART_READER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void    *handle;
    uint32_t partition_index;
    bool     open;
} dxb_part_reader_t;

bool   dxb_part_reader_open(dxb_part_reader_t *r, uint32_t partition_index);
size_t dxb_part_reader_read(dxb_part_reader_t *r, uint64_t byte_offset, void *dst, size_t len);
void   dxb_part_reader_close(dxb_part_reader_t *r);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_STORAGE_PART_READER_H */
