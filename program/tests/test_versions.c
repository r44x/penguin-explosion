/* The known builds: which can be played, which are untested (the Japanese releases, never run here),
   and finding a build by title and version or by build ID. IDs only, no game data. */
#include "test.h"

#include "games/versions.h"

#include <stddef.h>

int main(void)
{
    const known_build *b;

    /* Western: 1.0.0, 1.0.2 and 1.0.3 are tested targets; 1.0.1 asks for an update */
    CHECK((b = versions_find_build(0x01007A0011878000ull, 196608)) != NULL && b->support == BUILD_TARGET && versions_playable(b));
    CHECK((b = versions_find_build(0x01008FA01187A000ull, 131072)) != NULL && b->support == BUILD_TARGET);
    CHECK((b = versions_find_build(0x01007A0011878000ull, 65536)) != NULL && !versions_playable(b));
    /* Japan: played and recompiled like the others, but marked untested */
    CHECK((b = versions_find_build(0x01003C7012B12000ull, 65536)) != NULL && b->support == BUILD_UNTESTED && versions_playable(b));
    CHECK((b = versions_find_build(0x0100F82012B14000ull, 0)) != NULL && b->support == BUILD_UNTESTED && versions_playable(b));
    CHECK(!versions_playable(NULL));
    /* an installed copy: by title and version first, else by its build ID (any case) */
    CHECK((b = versions_find(0, 0, "d9ce9fbdd7dc9e1ddaccd5c97f84edd5c64c4059")) != NULL && b->support == BUILD_UNTESTED);
    CHECK((b = versions_find(0x01008FA01187A000ull, 131072, NULL)) != NULL && b->support == BUILD_TARGET);
    CHECK(versions_find(0x0123456789ABCDEFull, 7, "") == NULL);
    /* every Japanese build is untested, every Western one is not */
    for (int i = 0; (b = versions_build(i)) != NULL; i++) {
        const known_title *t = versions_find_title(b->title_id);
        CHECK(t != NULL);
        if (t) CHECK((b->support == BUILD_UNTESTED) == (t->family_id[0] == 'j'));
    }
    TEST_DONE();
}
