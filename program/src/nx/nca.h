/* Nintendo Content Archives (NCA3): the encrypted files inside NSPs and XCIs. The header is AES-XTS with
 * header_key; sections are AES-CTR with a key from the key area (game cards, most eShop content) or from
 * a ticket (titlekey). Updates patch the base game's RomFS through BKTR (indirect + AES-CTR-Ex) tables. */
#ifndef PEN_NX_NCA_H
#define PEN_NX_NCA_H

#include "crypto/keys.h"
#include "nx/storage.h"

enum { NCA_PROGRAM = 0, NCA_META = 1, NCA_CONTROL = 2, NCA_MANUAL = 3, NCA_DATA = 4, NCA_PUBLIC_DATA = 5 };
enum { NCA_FS_ROMFS = 0, NCA_FS_PFS0 = 1 };
enum { NCA_ENC_NONE = 1, NCA_ENC_XTS = 2, NCA_ENC_CTR = 3, NCA_ENC_BKTR = 4 };

typedef struct {
    bool present;
    uint64_t offset, size;      /* in the NCA */
    uint8_t fs_type, hash_type, enc_type;
    uint8_t ctr_hi[8];          /* upper 8 bytes of the CTR counter */
    uint64_t data_off, data_size;   /* the PFS0 or the RomFS (IVFC data level), from the section start */
    uint64_t hash_off, hash_size;   /* the hash table over the data (SHA-256 per block) */
    uint32_t block_size;            /* data block size the hash table covers, 0 if unknown */
    uint64_t indirect_off, indirect_size, ctrex_off, ctrex_size;   /* BKTR tables, from the section start */
    uint32_t indirect_count, ctrex_count;
    storage *dec;               /* decrypted section, opened on first use */
} nca_section;

typedef struct {
    storage *raw;
    uint8_t header[0xC00];      /* decrypted */
    uint8_t content_type, distribution, key_gen;
    uint64_t program_id;
    uint32_t content_index;
    uint32_t sdk_version;
    bool has_rights;
    uint8_t rights_id[16];
    bool have_key;
    uint8_t key[16];            /* section CTR key */
    char key_problem[160];      /* why have_key is false */
    nca_section sec[4];
} nca;

/* Decrypts and checks the header and works out the section key. raw must outlive the nca.
 * Returns false (with msg) if the header can't be read; a missing section key only clears have_key. */
bool nca_open(nca *n, storage *raw, const keys_set *k, char *msg, size_t cap);
void nca_close(nca *n);

/* The decrypted section (owned by the nca). NULL if missing, no key, or an unsupported encryption. */
storage *nca_section_storage(nca *n, int idx);
/* The section's file system: its PFS0 or RomFS data level. Caller closes it. */
storage *nca_fs(nca *n, int idx);
/* First section of that fs type, or -1. */
int nca_find_fs(const nca *n, int fs_type);

/* An update's RomFS section: the update NCA's BKTR section patched over the base NCA's RomFS section
 * (the whole section, hash levels included). Both NCAs must outlive it. Caller closes it. */
storage *nca_patched_section(nca *update, nca *base, char *msg, size_t cap);
/* The same, cut to the RomFS itself. */
storage *nca_patched_romfs(nca *update, nca *base, char *msg, size_t cap);

/* Checks every block of a section's data against its hash table. section is the decrypted (or patched)
 * section storage, s its description. progress(done, total) may be NULL. bad gets the first bad block. */
bool nca_verify_section(storage *section, const nca_section *s, void (*progress)(uint64_t, uint64_t, void *),
                        void *user, uint64_t *bad);

const char *nca_content_type_name(int type);

#endif
