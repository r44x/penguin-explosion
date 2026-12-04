/* A list of choices a game shows through the offline web applet (0x17), read from the page's address.
   Prinny 1 shows its save slots this way: the document "s.htdocs/s.htm?<query>", where the query is
   base64 of a zlib stream of JSON, [["title","text"], ...]. Its page (save.js) links entry i to
   "http://localhost/?id=<i>"; following that link ends the applet with exit reason 3 (the last URL),
   which the game reads back (DESIGN.md, "Saving"). */
#ifndef PEN_HOS_WEB_CHOICES_H
#define PEN_HOS_WEB_CHOICES_H

#include <stdbool.h>
#include <stddef.h>

#define WEB_CHOICES_MAX 32

typedef struct {
    int count;
    char title[WEB_CHOICES_MAX][96];    /* UTF-8; HTML tags taken out, longer text cut */
    char text[WEB_CHOICES_MAX][320];    /* may hold line breaks */
} web_choices;

/* Reads the choices from a document path or URL with a query. False when it has none, or it isn't
   such a list (the page is then not one this program knows how to show). */
bool web_choices_parse(const char *document, web_choices *out);

/* The address the page links choice i to (what the game reads back). */
void web_choices_url(int i, char *out, size_t cap);

#endif
