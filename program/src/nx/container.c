#include "nx/container.h"
#include "core/fs.h"

#include <stdio.h>
#include <string.h>

bool container_is_candidate(const char *path)
{
    return fs_has_ext(path, ".nsp") || fs_has_ext(path, ".xci") || fs_has_ext(path, ".nsz") ||
           fs_has_ext(path, ".xcz");
}

static bool open_xci(container *c, char *msg, size_t cap)
{
    uint8_t h[0x200];
    uint64_t base = 0, root_off;
    pfs root;
    const pfs_entry *secure;

    /* the card header; dumps that kept the card's key area have 0x1000 bytes in front of it */
    if (!storage_read(c->file, 0, h, sizeof h) || memcmp(h + 0x100, "HEAD", 4) != 0) {
        base = 0x1000;
        if (!storage_read(c->file, base, h, sizeof h) || memcmp(h + 0x100, "HEAD", 4) != 0) {
            snprintf(msg, cap, "not a game card image (no HEAD)");
            return false;
        }
    }
    root_off = base + rd64(h + 0x130);
    if (!pfs_open(&root, c->file, root_off)) {
        snprintf(msg, cap, "game card root partition is damaged");
        return false;
    }
    secure = pfs_find(&root, "secure");
    if (!secure || !pfs_open(&c->entries, c->file, secure->offset)) {
        pfs_free(&root);
        snprintf(msg, cap, "game card has no readable secure partition (trimmed too far?)");
        return false;
    }
    pfs_free(&root);
    c->part = c->file;
    return true;
}

bool container_open(container *c, const char *path, char *msg, size_t cap)
{
    memset(c, 0, sizeof *c);
    if (fs_has_ext(path, ".nsz") || fs_has_ext(path, ".xcz")) {
        snprintf(msg, cap, "compressed dump (NSZ/XCZ): decompress it to NSP/XCI first");
        return false;
    }
    c->file = storage_open_file(path);
    if (!c->file) {
        snprintf(msg, cap, "can't open the file");
        return false;
    }
    if (pfs_open(&c->entries, c->file, 0)) {
        c->kind = CONTAINER_NSP;
        c->part = c->file;
        return true;
    }
    if (open_xci(c, msg, cap)) {
        c->kind = CONTAINER_XCI;
        return true;
    }
    storage_close(c->file);
    c->file = NULL;
    return false;
}

void container_close(container *c)
{
    pfs_free(&c->entries);
    storage_close(c->file);
    memset(c, 0, sizeof *c);
}
