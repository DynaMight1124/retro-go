/*
 * ThumbyCraft — chunk store, Retro-Go POSIX backend.
 *
 * Implements the craft_chunk_store.h interface.
 * Storage model: one file per chunk, named "<cx>_<cz>.cnk", grouped under
 * a per-region directory under <RG_BASE_PATH_SAVES>/thumbycraft:
 *
 *   <RG_BASE_PATH_SAVES>/thumbycraft/scratch/<cx>_<cz>.cnk
 *   <RG_BASE_PATH_SAVES>/thumbycraft/slot0/<cx>_<cz>.cnk ... slot3/<cx>_<cz>.cnk
 */

#include "craft_chunk_store.h"
#include "rg_system.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CS_MAGIC        0x344D4354u   /* 'TCM4' */
#define CS_SECTOR_SIZE  4096u
#define REGION_COUNT    5

#define OFF_MAGIC      0
#define OFF_NONCE      4
#define OFF_CX         8
#define OFF_CZ         12
#define OFF_COUNT      16
#define OFF_MODS       20

static int      s_region = -1;
static uint32_t s_nonce;

/* Shared 4 KB sector buffer in PSRAM (cold path: SD chunk I/O only).
 * Reused by load / save / copy — bounded to one chunk-op at a time. */
static uint8_t *s_page = NULL;

static void ensure_page(void) {
    if (!s_page) {
        s_page = rg_alloc(CS_SECTOR_SIZE, MEM_SLOW);
    }
}

/* 256-bit bloom-style filter for "does this region have a file for (cx, cz)?" */
static uint8_t s_exists_bm[32];

static uint32_t exists_hash(int cx, int cz) {
    uint32_t h = (uint32_t)cx * 0x9E3779B1u + (uint32_t)cz * 0x85EBCA77u;
    h ^= h >> 16;
    return h & 0xFFu;
}

static bool exists_test(int cx, int cz) {
    uint32_t h = exists_hash(cx, cz);
    return (s_exists_bm[h >> 3] >> (h & 7)) & 1;
}

static void exists_set(int cx, int cz) {
    uint32_t h = exists_hash(cx, cz);
    s_exists_bm[h >> 3] |= (uint8_t)(1u << (h & 7));
}

static void exists_clear_all(void) { memset(s_exists_bm, 0, sizeof(s_exists_bm)); }

/* Parse "<cx>_<cz>.cnk" → (cx, cz). Returns true on success. */
static bool parse_chunk_name(const char *name, int *out_cx, int *out_cz) {
    int cx = 0, cz = 0, n = 0;
    if (sscanf(name, "%d_%d.cnk%n", &cx, &cz, &n) >= 2 && name[n] == '\0') {
        if (out_cx) *out_cx = cx;
        if (out_cz) *out_cz = cz;
        return true;
    }
    return false;
}

static const char *region_dir_name(int region) {
    static const char *const dir_names[REGION_COUNT] = {
        "slot0",
        "slot1",
        "slot2",
        "slot3",
        "scratch"
    };
    if ((unsigned)region >= REGION_COUNT) return dir_names[0];
    return dir_names[region];
}

static const char *region_dir(int region) {
    static char path[256];
    snprintf(path, sizeof(path), "%s/thumbycraft/%s", RG_BASE_PATH_SAVES, region_dir_name(region));
    return path;
}

/* Build path into `out` */
static void chunk_path(char *out, size_t out_len, int region, int cx, int cz) {
    snprintf(out, out_len, "%s/%d_%d.cnk", region_dir(region), cx, cz);
}

static void mkdir_once(void) {
    static bool done = false;
    if (done) return;
    done = true;
    rg_storage_mkdir(RG_BASE_PATH_SAVES "/thumbycraft");
}

static void mkdir_region(int region) {
    mkdir_once();
    rg_storage_mkdir(region_dir(region));
}

/* --- Encoding helpers ------------------------------------------ */

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t rd_i32(const uint8_t *p) { return (int32_t)rd32(p); }

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

static void wr_i32(uint8_t *p, int32_t v) { wr32(p, (uint32_t)v); }

static uint32_t crc32_calc(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int j = 0; j < 8; j++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
    }
    return ~c;
}

/* Validate a 4 KB sector buffer against `nonce`. */
static bool validate_header(const uint8_t *p, uint32_t nonce,
                             int *out_cx, int *out_cz, int *out_count) {
    if (rd32(p + OFF_MAGIC) != CS_MAGIC) return false;
    if (rd32(p + OFF_NONCE) != nonce)    return false;
    uint32_t cnt = rd32(p + OFF_COUNT) & 0xFFFFu;
    if (cnt > CHUNK_STORE_MAX_MODS_PER_CHUNK) return false;
    uint32_t data_end = OFF_MODS + cnt * sizeof(ChunkMod);
    if (data_end + 4 > CS_SECTOR_SIZE) return false;
    uint32_t stored = rd32(p + data_end);
    if (crc32_calc(p, data_end) != stored) return false;
    if (out_cx)    *out_cx    = rd_i32(p + OFF_CX);
    if (out_cz)    *out_cz    = rd_i32(p + OFF_CZ);
    if (out_count) *out_count = (int)cnt;
    return true;
}

static void build_sector(uint32_t nonce, int cx, int cz,
                          const ChunkMod *mods, int n, uint8_t *page) {
    memset(page, 0xFF, CS_SECTOR_SIZE);
    wr32   (page + OFF_MAGIC, CS_MAGIC);
    wr32   (page + OFF_NONCE, nonce);
    wr_i32 (page + OFF_CX,    cx);
    wr_i32 (page + OFF_CZ,    cz);
    page[OFF_COUNT]     = (uint8_t)(n & 0xFF);
    page[OFF_COUNT + 1] = (uint8_t)((n >> 8) & 0xFF);
    page[OFF_COUNT + 2] = 0;
    page[OFF_COUNT + 3] = 0;
    for (int i = 0; i < n; i++) {
        page[OFF_MODS + i * 4 + 0] = mods[i].lx;
        page[OFF_MODS + i * 4 + 1] = mods[i].y;
        page[OFF_MODS + i * 4 + 2] = mods[i].lz;
        page[OFF_MODS + i * 4 + 3] = mods[i].blk;
    }
    uint32_t data_end = OFF_MODS + (uint32_t)n * sizeof(ChunkMod);
    uint32_t crc = crc32_calc(page, data_end);
    wr32(page + data_end, crc);
}

/* --- Public API ------------------------------------------------- */

void craft_chunk_store_bind(int region, uint32_t nonce) {
    if (region < 0 || region >= REGION_COUNT) return;
    s_region = region;
    s_nonce  = nonce;

    exists_clear_all();
    DIR *d = opendir(region_dir(region));
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        int cx, cz;
        if (parse_chunk_name(de->d_name, &cx, &cz)) {
            exists_set(cx, cz);
        }
    }
    closedir(d);
}

int      craft_chunk_store_bound(void)       { return s_region; }
uint32_t craft_chunk_store_bound_nonce(void) { return s_nonce; }

int craft_chunk_store_load(int chunk_x, int chunk_z,
                            ChunkMod *out, int max_entries) {
    if (s_region < 0) return 0;
    if (!exists_test(chunk_x, chunk_z)) return 0;

    char path[256];
    chunk_path(path, sizeof(path), s_region, chunk_x, chunk_z);

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;

    ensure_page();
    size_t br = fread(s_page, 1, CS_SECTOR_SIZE, fp);
    fclose(fp);

    if (br < OFF_MODS) return 0;
    if (br < CS_SECTOR_SIZE) memset(s_page + br, 0xFF, CS_SECTOR_SIZE - br);

    int count = 0;
    if (!validate_header(s_page, s_nonce, NULL, NULL, &count)) return 0;
    if (count > max_entries) count = max_entries;
    for (int i = 0; i < count; i++) {
        out[i].lx  = s_page[OFF_MODS + i * 4 + 0];
        out[i].y   = s_page[OFF_MODS + i * 4 + 1];
        out[i].lz  = s_page[OFF_MODS + i * 4 + 2];
        out[i].blk = s_page[OFF_MODS + i * 4 + 3];
    }
    return count;
}

bool craft_chunk_store_save(int chunk_x, int chunk_z,
                             const ChunkMod *mods, int n) {
    if (s_region < 0) return false;
    if (n > CHUNK_STORE_MAX_MODS_PER_CHUNK) n = CHUNK_STORE_MAX_MODS_PER_CHUNK;

    char path[256];
    chunk_path(path, sizeof(path), s_region, chunk_x, chunk_z);

    if (n == 0) {
        unlink(path);   /* ignore failure */
        return true;
    }

    mkdir_region(s_region);
    ensure_page();
    build_sector(s_nonce, chunk_x, chunk_z, mods, n, s_page);
    exists_set(chunk_x, chunk_z);

    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    uint32_t data_end = OFF_MODS + (uint32_t)n * sizeof(ChunkMod);
    uint32_t end = data_end + 4;
    size_t bw = fwrite(s_page, 1, end, fp);
    fclose(fp);

    return bw == end;
}

void craft_chunk_store_erase_region(int region) {
    if (region < 0 || region >= REGION_COUNT) return;

    DIR *d = opendir(region_dir(region));
    if (!d) return;

    struct dirent *de;
    char path[256];
    while ((de = readdir(d)) != NULL) {
        int cx, cz;
        if (parse_chunk_name(de->d_name, &cx, &cz)) {
            snprintf(path, sizeof(path), "%s/%s", region_dir(region), de->d_name);
            unlink(path);
        }
    }
    closedir(d);
    if (region == s_region) exists_clear_all();
}

void craft_chunk_store_copy(int src_region, uint32_t src_nonce,
                             int dst_region, uint32_t dst_nonce) {
    if (src_region < 0 || src_region >= REGION_COUNT) return;
    if (dst_region < 0 || dst_region >= REGION_COUNT) return;
    if (src_region == dst_region && src_nonce == dst_nonce) return;

    mkdir_region(dst_region);

    DIR *d = opendir(region_dir(src_region));
    if (!d) return;

    struct dirent *de;
    char src_path[256], dst_path[256];
    ensure_page();
    static ChunkMod *tmp_mods = NULL;
    if (!tmp_mods) tmp_mods = rg_alloc(CHUNK_STORE_MAX_MODS_PER_CHUNK * sizeof(ChunkMod), MEM_SLOW);

    while ((de = readdir(d)) != NULL) {
        int cx, cz;
        if (parse_chunk_name(de->d_name, &cx, &cz)) {
            snprintf(src_path, sizeof(src_path), "%s/%s", region_dir(src_region), de->d_name);

            FILE *sfp = fopen(src_path, "rb");
            if (!sfp) continue;
            size_t br = fread(s_page, 1, CS_SECTOR_SIZE, sfp);
            fclose(sfp);
            if (br < OFF_MODS) continue;
            if (br < CS_SECTOR_SIZE) memset(s_page + br, 0xFF, CS_SECTOR_SIZE - br);

            int scx, scz, scnt;
            if (!validate_header(s_page, src_nonce, &scx, &scz, &scnt)) continue;

            /* Snapshot mods into tmp_mods so build_sector can stomp s_page. */
            for (int i = 0; i < scnt; i++) {
                tmp_mods[i].lx  = s_page[OFF_MODS + i * 4 + 0];
                tmp_mods[i].y   = s_page[OFF_MODS + i * 4 + 1];
                tmp_mods[i].lz  = s_page[OFF_MODS + i * 4 + 2];
                tmp_mods[i].blk = s_page[OFF_MODS + i * 4 + 3];
            }
            build_sector(dst_nonce, scx, scz, tmp_mods, scnt, s_page);

            chunk_path(dst_path, sizeof(dst_path), dst_region, scx, scz);
            FILE *dfp = fopen(dst_path, "wb");
            if (!dfp) continue;
            uint32_t data_end = OFF_MODS + (uint32_t)scnt * sizeof(ChunkMod);
            uint32_t end = data_end + 4;
            fwrite(s_page, 1, end, dfp);
            fclose(dfp);
        }
    }
    closedir(d);
}
