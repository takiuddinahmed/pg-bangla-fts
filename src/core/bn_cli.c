/* bn_cli -- run the linguistic core without a database.
 *
 * This is what makes the core testable in CI in milliseconds, fuzzable
 * directly, and comparable against the Lucene oracle. It is a first-class part
 * of the test strategy, not a debugging toy.
 *
 * Usage:
 *   bn_cli [--profile NAME] [--stage normalize|fold|stem|lexize] < words.txt
 *   bn_cli --selftest
 *
 * Reads one whitespace-delimited token per line, writes TSV:
 *   <input>\t<result>\t<output>
 * where result is LEXEME | STOPWORD | NOT_CLAIMED.
 */

#include "bn_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXLINE 4096

static void
usage(void)
{
    fputs("usage: bn_cli [--profile conservative|aggressive|lucene-compat]\n"
          "              [--stage normalize|fold|stem|lexize]\n"
          "              [--min-stem N]   (tuning aid, not a product knob)\n"
          "       bn_cli --selftest\n", stderr);
}

int
main(int argc, char **argv)
{
    const char *pname = "conservative";
    const char *stage = "lexize";
    int min_override = -1;   /* tuning aid for gold-set work; not a product knob */
    char line[MAXLINE];
    const bn_profile *p;
    static bn_stopset stops;
    static bn_protectset prot;   /* static: ~15 KB, too big for the stack */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--selftest") == 0) {
            int bad = bn_selftest();
            printf("selftest: %s (%d violation%s)\n",
                   bad ? "FAIL" : "OK", bad, bad == 1 ? "" : "s");
            return bad ? 1 : 0;
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            pname = argv[++i];
        } else if (strcmp(argv[i], "--min-stem") == 0 && i + 1 < argc) {
            char *end;
            long v = strtol(argv[++i], &end, 10);
            if (*end != '\0' || v < 0 || v > 255) {
                fprintf(stderr, "bn_cli: --min-stem must be 0..255\n");
                return 2;
            }
            min_override = (int) v;
        } else if (strcmp(argv[i], "--stage") == 0 && i + 1 < argc) {
            stage = argv[++i];
        } else {
            usage();
            return 2;
        }
    }

    p = bn_profile_by_name(pname);
    if (p == NULL) {
        fprintf(stderr, "bn_cli: unknown profile '%s'\n", pname);
        return 2;
    }
    bn_profile tuned;
    if (min_override >= 0) {
        tuned = *p;
        tuned.min_stem_cp = (uint8_t) min_override;
        p = &tuned;
    }
    bn_stopset_init(&stops, p);
    bn_protectset_init(&prot, p);

    while (fgets(line, sizeof line, stdin) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = '\0';
        if (n == 0)
            continue;

        if (strcmp(stage, "lexize") == 0) {
            char out[MAXLINE];
            size_t ob = 0;
            bn_result r = bn_lexize_utf8(line, n, out, sizeof out, &ob, p, &stops, &prot);

            static const char *const names[] = {
                "LEXEME", "STOPWORD", "NOT_CLAIMED",
                "ERR_BAD_UTF8", "ERR_TOO_LONG", "ERR_OUTPUT"
            };
            if (r == BN_LEXEME)
                printf("%s\tLEXEME\t%.*s\n", line, (int) ob, out);
            else
                printf("%s\t%s\t-\n", line, names[r]);
        } else {
            uint32_t cp[MAXLINE];
            char out[MAXLINE];
            size_t len = bn_utf8_decode(line, n, cp, sizeof cp / sizeof cp[0]);
            size_t ob;

            if (len == (size_t) -1) {
                printf("%s\tBAD_UTF8\t-\n", line);
                continue;
            }
            /* Stages compose in the documented order; each is cumulative so
             * that `--stage fold` shows normalize+fold, matching the pipeline. */
            len = bn_normalize(cp, len, p);
            if (strcmp(stage, "fold") == 0 || strcmp(stage, "stem") == 0)
                len = bn_fold(cp, len, p);
            if (strcmp(stage, "stem") == 0)
                len = bn_stem(cp, len, p);

            ob = bn_utf8_encode(cp, len, out, sizeof out);
            if (ob == (size_t) -1)
                printf("%s\tENCODE_FAIL\t-\n", line);
            else
                printf("%s\tOK\t%.*s\n", line, (int) ob, out);
        }
    }
    return 0;
}
