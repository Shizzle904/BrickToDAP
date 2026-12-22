/* bu_text_subst: emoji and invisible code points the bundled fonts cannot draw. */
#include "bu_text_subst.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void eq(const char *in, const char *want) {
    char b[128];
    const char *r = bu_text_subst(in, b, sizeof(b));
    if (strcmp(r, want) != 0) { fprintf(stderr, "[%s] -> [%s], want [%s]\n", in, r, want); assert(0); }
}

int main(void) {
    char b[128];
    const char *plain = "纸上的海 ♪ Café – 第１话";
    assert(bu_text_subst(plain, b, sizeof(b)) == plain);   /* untouched text is not even copied */
    assert(bu_text_subst("", b, sizeof(b))[0] == 0);

    eq("✅已完结✨", "✔已完结✦");
    eq("(⩌⩊⩌)", "(∪∩∪)");
    eq("❤\xEF\xB8\x8F海", "❤海");                          /* variation selector */
    eq("a\xE2\x80\x8B" "b", "ab");                         /* zero-width space */
    eq("💕海🎧", "♥海♪");
    eq("👩‍💻海🏽", "海");                                       /* joined emoji, skin tone */
    eq("𝓐𝐛𝟗", "Ab9");
    eq("𠮷野", "〓野");
    eq("🚀", "");
    eq("海\xE2\x9C", "海\xE2\x9C");                         /* cut-off tail stays as it was */
    eq("✅\xE2\x9C", "✔\xE2\x9C");

    /* Never splits a character at the end of the buffer */
    char s[8];
    assert(strcmp(bu_text_subst("✅海海", s, 8), "✔海") == 0);
    assert(strcmp(bu_text_subst("海海海✅", s, 8), "海海") == 0);
    for (int cp = 1; cp < 0x110000; cp++) assert(bu_cp_subst(cp) <= 0xFFFF);
    puts("test_text_subst: OK");
    return 0;
}
