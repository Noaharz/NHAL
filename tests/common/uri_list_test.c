/*
 * text/uri-list für Datei-Drops unter Linux: file:-URIs mit und ohne
 * localhost, Kommentare, CRLF, %XX, fremde Rechner und andere Schemata
 * fallen weg, zu lange Pfade und kodiertes NUL ebenso.
 */
#include "common/window/uri_list.h"
#include "check.h"

#include <stdio.h>
#include <string.h>

int main(void) {
    static const char list[] = "# Kommentar\r\n"
                               "file:///daten/a/Bild%20eins.png\r\n"
                               "file://localhost/tmp/b.txt\n"
                               "file://anderer/c.txt\n"
                               "https://example.org/d\n"
                               "file:/e\n"
                               "\n"
                               "file:///f%00g\n"
                               "file:///kaputt%2\n"
                               "file:///%C3%A4%c3%b6\n"
                               "file:///ohne-ende";
    const char* want[] = { "/daten/a/Bild eins.png", "/tmp/b.txt", "/e", "/\xC3\xA4\xC3\xB6", "/ohne-ende" };
    char out[64];
    const char* c = list;
    int n = 0;
    while (nhal_uri_list_next(&c, list + sizeof list - 1, out, sizeof out)) {
        CHECK(n < 5);
        if (n < 5) CHECK(strcmp(out, want[n]) == 0);
        ++n;
    }
    CHECK(n == 5);
    /* Puffer zu klein: Pfad fällt weg, der nächste kommt */
    static const char two[] = "file:///sehr/langer/pfad\nfile:///k\n";
    char small[8];
    c = two;
    CHECK(nhal_uri_list_next(&c, two + sizeof two - 1, small, sizeof small) && strcmp(small, "/k") == 0);
    CHECK(!nhal_uri_list_next(&c, two + sizeof two - 1, small, sizeof small));
    printf("uri_list_test: %d Pfade, Kommentare, fremde Rechner und kaputte Kodierung geprüft\n", n);
    return check_report("uri_list_test");
}
