#include "games/versions.h"

#include <stddef.h>
#include <string.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

/* Western titles cover North America and Europe/Australia (one ID each, English + French for Prinny 1,
 * English for Prinny 2). The Japanese release has its own titles. The bundle (and its two-game cartridge)
 * holds these same applications. */
static const known_title g_titles[] = {
    {0x01007A0011878000ull, GAME_PRINNY1, "prinny1", "Western", "west", "Prinny: Can I Really Be the Hero?"},
    {0x01008FA01187A000ull, GAME_PRINNY2, "prinny2", "Western", "west", "Prinny 2: Dawn of Operation Panties, Dood!"},
    {0x01003C7012B12000ull, GAME_PRINNY1, "prinny1", "Japan", "jpn", "Prinny (Japan)"},
    {0x0100F82012B14000ull, GAME_PRINNY2, "prinny2", "Japan", "jpn", "Prinny 2 (Japan)"},
};

/* Build IDs from the public title database or from dumps; NULL until one is seen.
 * Confirmed from control.nacp: v196608 = 1.0.3. v65536 = 1.0.1 (the NA bundle cart says "Rev 1.0.1");
 * v131072 = 1.0.2 by NIS's numbering (build IDs read from the Western 1.0.2 updates, 2026-12-04: a common
 * update, so it is a target too). */
static const known_build g_builds[] = {
    {0x01007A0011878000ull, 0, "1.0.0", "E2611F3937023235650233AADF8F31AD2355472C", BUILD_TARGET},
    {0x01007A0011878000ull, 65536, "1.0.1", NULL, BUILD_UPDATE_RECOMMENDED},
    {0x01007A0011878000ull, 131072, "1.0.2", "446BDEA59448C776078092EE1161B3F425B132D6", BUILD_TARGET},
    {0x01007A0011878000ull, 196608, "1.0.3", "2548ED8D15898F26CFDCF763681E320C5A3448C6", BUILD_TARGET},
    {0x01008FA01187A000ull, 0, "1.0.0", "D638F8CAD17CCA9916EF362FB43AFD0E3F46341F", BUILD_TARGET},
    {0x01008FA01187A000ull, 65536, "1.0.1", NULL, BUILD_UPDATE_RECOMMENDED},
    {0x01008FA01187A000ull, 131072, "1.0.2", "6006B6D47B039A80EC3F34F8621065869DF8DA7A", BUILD_TARGET},
    {0x01008FA01187A000ull, 196608, "1.0.3", "DE1B0A195E134E2FDBBA560484AA4612700725B1", BUILD_TARGET},
    /* Japan: no dump available to test with (the user, 2026-12-04), so they recompile and play like the
     * Western builds but are marked untested everywhere they're shown */
    {0x01003C7012B12000ull, 0, "1.0.0", NULL, BUILD_UNTESTED},
    {0x01003C7012B12000ull, 65536, "1.0.1", "734C934DF7EDF8940EAECEB2D9FE07F12505948C", BUILD_UNTESTED},
    {0x0100F82012B14000ull, 0, "1.0.0", NULL, BUILD_UNTESTED},
    {0x0100F82012B14000ull, 65536, "1.0.1", "D9CE9FBDD7DC9E1DDACCD5C97F84EDD5C64C4059", BUILD_UNTESTED},
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

const known_title *versions_find_title(uint64_t title_id)
{
    for (int i = 0; i < COUNT(g_titles); i++)
        if (g_titles[i].title_id == title_id)
            return &g_titles[i];
    return NULL;
}

const known_build *versions_find_build(uint64_t title_id, uint32_t version)
{
    for (int i = 0; i < COUNT(g_builds); i++)
        if (g_builds[i].title_id == title_id && g_builds[i].version == version)
            return &g_builds[i];
    return NULL;
}

const known_build *versions_find_build_id(const char *hex)
{
    for (int i = 0; i < COUNT(g_builds); i++)
        if (g_builds[i].build_id && strcasecmp(g_builds[i].build_id, hex) == 0)
            return &g_builds[i];
    return NULL;
}

bool versions_playable(const known_build *b) { return b && (b->support == BUILD_TARGET || b->support == BUILD_UNTESTED); }

const known_build *versions_find(uint64_t title_id, uint32_t version, const char *build_id_hex)
{
    const known_build *b = versions_find_build(title_id, version);
    return b ? b : build_id_hex && build_id_hex[0] ? versions_find_build_id(build_id_hex) : NULL;
}

const known_title *versions_title(int i) { return i >= 0 && i < COUNT(g_titles) ? &g_titles[i] : NULL; }
const known_build *versions_build(int i) { return i >= 0 && i < COUNT(g_builds) ? &g_builds[i] : NULL; }

const char *versions_game_name(int game)
{
    return game == GAME_PRINNY1 ? "Prinny: Can I Really Be the Hero?"
         : game == GAME_PRINNY2 ? "Prinny 2: Dawn of Operation Panties, Dood!" : "?";
}
