/* fsp-srv: the game's RomFS (read-only, straight from the dump with the update applied) and its
   save data (a folder per save under the data folder, laid out like the Switch's). */
#include "core/fs.h"
#include "core/log.h"
#include "hos/services/common.h"
#include "nx/storage.h"

#include <stdio.h>
#include <stdlib.h>

#define FS_PATH_NOT_FOUND 0x202u
#define FS_PATH_EXISTS 0x402u
#define FS_OUT_OF_RANGE 0xD401u
#define FS_INVALID_PATH 0x177202u

/* ---- IStorage over the RomFS ---- */

static uint32_t romfs_storage(hos_object *self, ipc_req *r)
{
    storage *s = r->k->cfg.romfs;
    (void)self;
    switch (r->cmd) {
    case 0: {   /* Read(u64 offset, u64 size, B buffer) */
        uint64_t off = ipc_in_u64(r, 0), size = ipc_in_u64(r, 8);
        const ipc_buffer *b = out_buf(r);
        if (!b || size > b->size || !mem_ok(b->addr, (uint32_t)size, MEM_W))
            return FS_OUT_OF_RANGE;
        if (off > s->size || size > s->size - off)
            return FS_OUT_OF_RANGE;
        if (size && !storage_read(s, off, mem_ptr(b->addr), (size_t)size))
            return 0x3E802u;   /* read error */
        return 0;
    }
    case 4: ipc_out_u64(r, s->size); return 0;   /* GetSize */
    default: return ipc_unwritten(r);
    }
}

/* ---- a host folder as an IFileSystem ---- */

typedef struct {
    char root[PEN_PATH_MAX];
} hostfs;

typedef struct {
    FILE *f;
    bool writable;
} hostfile;

typedef struct {
    char path[PEN_PATH_MAX];
    uint32_t pos, count;
    uint32_t mode;
} hostdir;

/* The guest path from the X buffer, mapped under root. Rejects "..". */
static bool host_path(const hostfs *fs, const ipc_req *r, int which, char *out)
{
    char p[0x302];
    const ipc_buffer *x;
    size_t n;
    if ((uint32_t)which >= r->nx)
        return false;
    x = &r->x[which];
    n = x->size < sizeof p - 1 ? x->size : sizeof p - 1;
    if (!n || !mem_ok(x->addr, (uint32_t)n, MEM_R))
        return false;
    memcpy(p, mem_ptr(x->addr), n);
    p[n] = 0;
    if (p[0] != '/' || strstr(p, ".."))
        return false;
    snprintf(out, PEN_PATH_MAX, "%s%s", fs->root, p);
    for (char *c = out + strlen(fs->root); *c; c++)
        if (*c == '/')
            *c = PEN_PATH_SEP;
    {   /* no trailing separator */
        size_t len = strlen(out);
        if (len > strlen(fs->root) && (out[len - 1] == '/' || out[len - 1] == '\\'))
            out[len - 1] = 0;
    }
    return true;
}

static void file_destroy(hos_object *o)
{
    hostfile *hf = o->state;
    if (hf->f)
        fclose(hf->f);
    free(hf);
}

static uint32_t file_handle(hos_object *self, ipc_req *r)
{
    hostfile *hf = self->state;
    switch (r->cmd) {
    case 0: {   /* Read(u32 option, u64 offset, u64 size, B buffer) -> u64 read */
        uint64_t off = ipc_in_u64(r, 8), size = ipc_in_u64(r, 16);
        const ipc_buffer *b = out_buf(r);
        size_t got = 0;
        if (!b || size > b->size || (size && !mem_ok(b->addr, (uint32_t)size, MEM_W)))
            return FS_OUT_OF_RANGE;
        if (size && fs_seek(hf->f, (int64_t)off))
            got = fread(mem_ptr(b->addr), 1, (size_t)size, hf->f);
        ipc_out_u64(r, got);
        return 0;
    }
    case 1: {   /* Write(u32 option, u64 offset, u64 size, A buffer) */
        uint64_t off = ipc_in_u64(r, 8), size = ipc_in_u64(r, 16);
        const ipc_buffer *a = in_buf(r);
        if (!hf->writable)
            return 0x1E002u;   /* not opened for writing */
        if (!a || size > a->size || (size && !mem_ok(a->addr, (uint32_t)size, MEM_R)))
            return FS_OUT_OF_RANGE;
        if (size && (!fs_seek(hf->f, (int64_t)off) || fwrite(mem_ptr(a->addr), 1, (size_t)size, hf->f) != size))
            return 0x3E802u;
        return 0;
    }
    case 2: fflush(hf->f); return 0;   /* Flush */
    case 3: return fs_truncate(hf->f, (int64_t)ipc_in_u64(r, 0)) ? 0 : 0x3E802u;   /* SetSize */
    case 4: {   /* GetSize */
        long cur;
        fflush(hf->f);
        cur = ftell(hf->f);
        fseek(hf->f, 0, SEEK_END);
        ipc_out_u64(r, (uint64_t)ftell(hf->f));
        fseek(hf->f, cur, SEEK_SET);
        return 0;
    }
    default: return ipc_unwritten(r);
    }
}

typedef struct {
    hostdir *d;
    uint8_t *out;          /* guest buffer, or NULL to count */
    uint32_t cap, n, skip;
} dir_walk;

static bool dir_cb(const char *name, bool is_dir, void *user)
{
    dir_walk *w = user;
    if (!(w->d->mode & (is_dir ? 1u : 2u)))
        return true;
    if (w->skip) {
        w->skip--;
        return true;
    }
    if (w->out) {
        uint8_t e[0x310];
        char full[PEN_PATH_MAX];
        int64_t size = 0;
        if (w->n >= w->cap)
            return false;
        memset(e, 0, sizeof e);
        snprintf((char *)e, 0x301, "%s", name);
        e[0x304] = is_dir ? 0 : 1;
        if (!is_dir && fs_join(full, w->d->path, name))
            size = fs_size(full);
        memcpy(e + 0x308, &size, 8);
        memcpy(w->out + (size_t)w->n * sizeof e, e, sizeof e);
    }
    w->n++;
    return true;
}

static uint32_t dir_handle(hos_object *self, ipc_req *r)
{
    hostdir *d = self->state;
    switch (r->cmd) {
    case 0: {   /* Read(B buffer of 0x310-byte entries) -> u64 count */
        const ipc_buffer *b = out_buf(r);
        dir_walk w = {d, NULL, 0, 0, d->pos};
        if (!b || (b->size && !mem_ok(b->addr, b->size, MEM_W)))
            return FS_OUT_OF_RANGE;
        w.out = mem_ptr(b->addr);
        w.cap = b->size / 0x310;
        fs_list_dir(d->path, dir_cb, &w);
        d->pos += w.n;
        ipc_out_u64(r, w.n);
        return 0;
    }
    case 1: {   /* GetEntryCount */
        dir_walk w = {d, NULL, 0, 0, 0};
        fs_list_dir(d->path, dir_cb, &w);
        ipc_out_u64(r, w.n);
        return 0;
    }
    default: return ipc_unwritten(r);
    }
}

static bool rm_tree(const char *path);

static bool rm_cb(const char *name, bool is_dir, void *user)
{
    char full[PEN_PATH_MAX];
    if (!fs_join(full, user, name))
        return false;
    if (is_dir)
        rm_tree(full);
    else
        fs_remove(full);
    return true;
}

static bool rm_tree(const char *path)
{
    fs_list_dir(path, rm_cb, (void *)path);
    return fs_rmdir(path);
}

static uint32_t hostfs_handle(hos_object *self, ipc_req *r)
{
    hostfs *fs = self->state;
    char p[PEN_PATH_MAX], q[PEN_PATH_MAX];
    if (r->cmd <= 9 || r->cmd == 13 || r->cmd == 14) {
        if (!host_path(fs, r, 0, p))
            return FS_INVALID_PATH;
    }
    switch (r->cmd) {
    case 0: {   /* CreateFile(u32 option, u64 size, path) */
        FILE *f;
        if (fs_is_file(p) || fs_is_dir(p))
            return FS_PATH_EXISTS;
        if (!(f = fs_open(p, "wb")))
            return FS_PATH_NOT_FOUND;
        fs_truncate(f, (int64_t)ipc_in_u64(r, 8));
        fclose(f);
        return 0;
    }
    case 1: return fs_is_file(p) ? (fs_remove(p) ? 0 : 0x3E802u) : FS_PATH_NOT_FOUND;   /* DeleteFile */
    case 2:   /* CreateDirectory */
        if (fs_is_file(p) || fs_is_dir(p))
            return FS_PATH_EXISTS;
        return fs_mkdirs(p) ? 0 : FS_PATH_NOT_FOUND;
    case 3: return fs_is_dir(p) ? (fs_rmdir(p) ? 0 : 0x3E802u) : FS_PATH_NOT_FOUND;      /* DeleteDirectory */
    case 4: return fs_is_dir(p) ? (rm_tree(p) ? 0 : 0x3E802u) : FS_PATH_NOT_FOUND;       /* DeleteDirectoryRecursively */
    case 5: case 6:   /* RenameFile / RenameDirectory */
        if (!host_path(fs, r, 1, q))
            return FS_INVALID_PATH;
        if (!(r->cmd == 5 ? fs_is_file(p) : fs_is_dir(p)))
            return FS_PATH_NOT_FOUND;
        return fs_rename(p, q) ? 0 : FS_PATH_EXISTS;
    case 7:   /* GetEntryType */
        if (fs_is_dir(p)) { ipc_out_u32(r, 0); return 0; }
        if (fs_is_file(p)) { ipc_out_u32(r, 1); return 0; }
        return FS_PATH_NOT_FOUND;
    case 8: {   /* OpenFile(u32 mode, path): mode 1 read, 2 write, 4 append */
        uint32_t mode = ipc_in_u32(r, 0);
        hostfile *hf;
        FILE *f;
        if (!fs_is_file(p))
            return FS_PATH_NOT_FOUND;
        if (!(f = fs_open(p, (mode & 6) ? "r+b" : "rb")))
            return FS_PATH_NOT_FOUND;
        if (!(hf = calloc(1, sizeof *hf))) {
            fclose(f);
            return 0x3E802u;
        }
        hf->f = f;
        hf->writable = (mode & 6) != 0;
        {
            hos_object *o = ipc_object_new("fs::IFile", file_handle, hf);
            if (o) o->destroy = file_destroy;
            ipc_out_object(r, o);
        }
        return 0;
    }
    case 9: {   /* OpenDirectory(u32 mode, path): mode 1 directories, 2 files */
        hostdir *d;
        if (!fs_is_dir(p))
            return FS_PATH_NOT_FOUND;
        if (!(d = calloc(1, sizeof *d)))
            return 0x3E802u;
        snprintf(d->path, sizeof d->path, "%s", p);
        d->mode = ipc_in_u32(r, 0);
        ipc_out_object(r, ipc_object_new("fs::IDirectory", dir_handle, d));
        return 0;
    }
    case 10: return 0;                                       /* Commit */
    case 11: ipc_out_u64(r, 0x10000000); return 0;          /* GetFreeSpaceSize */
    case 12: ipc_out_u64(r, 0x20000000); return 0;          /* GetTotalSpaceSize */
    case 13:   /* CleanDirectoryRecursively */
        if (!fs_is_dir(p)) return FS_PATH_NOT_FOUND;
        fs_list_dir(p, rm_cb, p);
        return 0;
    default: return ipc_unwritten(r);
    }
}

static hos_object *open_hostfs(const char *name, const char *root)
{
    hostfs *fs = calloc(1, sizeof *fs);
    if (!fs)
        return NULL;
    snprintf(fs->root, sizeof fs->root, "%s", root);
    fs_mkdirs(fs->root);
    return ipc_object_new(name, hostfs_handle, fs);
}

/* ---- the proxy ---- */

/* SaveDataAttribute: u64 program id, 16-byte user id, u64 system save id, u8 type, u8 rank, u16 index */
static void save_folder(const kernel *k, const uint8_t *attr, char *out)
{
    uint64_t uid0 = rd64(attr + 8), uid1 = rd64(attr + 16);
    uint8_t type = attr[0x20];
    char sub[96];
    if (type == 1 && (uid0 || uid1))   /* account save */
        snprintf(sub, sizeof sub, "save%cuser-%016llX%016llX", PEN_PATH_SEP, (unsigned long long)uid1, (unsigned long long)uid0);
    else if (type == 3)                /* device save */
        snprintf(sub, sizeof sub, "save%cdevice", PEN_PATH_SEP);
    else
        snprintf(sub, sizeof sub, "save%ctype%u", PEN_PATH_SEP, type);
    fs_join(out, k->cfg.save_dir, sub);
}

static uint32_t fsp_srv(hos_object *self, ipc_req *r)
{
    (void)self;
    switch (r->cmd) {
    case 1: return 0;                        /* SetCurrentProcess */
    case 22: return 0;                       /* CreateSaveDataFileSystem: folders are made on open */
    case 51: case 59: {                      /* OpenSaveDataFileSystem(u8 space, SaveDataAttribute) */
        char dir[PEN_PATH_MAX];
        hos_object *o;
        if (r->in_size < 0x48)
            return FS_OUT_OF_RANGE;
        save_folder(r->k, r->in + 8, dir);
        LOGI(SUB_HOS, "save data: %s", dir);
        if (!(o = open_hostfs("fs::IFileSystem (save)", dir)))
            return 0x3E802u;
        ipc_out_object(r, o);
        return 0;
    }
    case 200: case 203:                      /* OpenDataStorageByCurrentProcess / OpenPatchDataStorage... */
        out_iface(r, "fs::IStorage (romfs)", romfs_storage);
        return 0;
    case 1003: return 0;                     /* DisableAutoSaveDataCreation */
    case 1005: ipc_out_u32(r, 0); return 0;  /* GetGlobalAccessLogMode */
    case 1006: return 0;                     /* OutputAccessLogToSdCard */
    case 1011: ipc_out_u32(r, 0); ipc_out_u32(r, 1); return 0;   /* GetProgramIndexForAccessLog */
    default: return ipc_unwritten(r);
    }
}

hos_object *service_fsp_srv(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("fsp-srv", fsp_srv, NULL);
}
