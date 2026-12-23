/* Matched C controls for examples/levenshtein_bench.velo. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
static const char *words[] = {
    "kitten",           "sitting",     "saturday",     "sunday",     "algorithm",
    "altruistic",       "levenshtein", "frankenstein", "vulkan",     "metal",
    "performance",      "permanence",  "exponential",  "polynomial", "supercalifragilistic",
    "supercomputerized"};
static int col[512];
static uint32_t masks[256];
static int scalar(const unsigned char *a, const unsigned char *b) {
    int m = strlen((const char *)a), n = strlen((const char *)b);
    for (int i = 0; i <= m; i++)
        col[i] = i;
    for (int j = 1; j <= n; j++) {
        int diag = col[0];
        col[0] = j;
        for (int i = 1; i <= m; i++) {
            int v = col[i] < col[i - 1] ? col[i] + 1 : col[i - 1] + 1;
            int sub = diag + (a[i - 1] != b[j - 1]);
            diag = col[i];
            col[i] = sub < v ? sub : v;
        }
    }
    return col[m];
}
static int myers(const unsigned char *a, const unsigned char *b) {
    int m = strlen((const char *)a), n = strlen((const char *)b);
    if (!m || m > 31) return scalar(a, b);
    for (int i = 0; i < m; i++)
        masks[a[i]] |= 1u << i;
    uint32_t top = 1u << (m - 1), pos = ~0u, neg = 0;
    int score = m;
    for (int i = 0; i < n; i++) {
        uint32_t eq = masks[b[i]], x = eq | neg, h = (((eq & pos) + pos) ^ pos) | eq;
        uint32_t p = neg | ~(h | pos), q = pos & h;
        if (p & top)
            score++;
        else if (q & top)
            score--;
        p = (p << 1) | 1;
        q <<= 1;
        pos = q | ~(x | p);
        neg = p & x;
    }
    for (int i = 0; i < m; i++)
        masks[a[i]] = 0;
    return score;
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000. + t.tv_nsec / 1.e6;
}
int main(void) {
    // Validate every distinct ordered pair before timing the repeated corpus.
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) {
            const unsigned char *a = (const unsigned char *)words[i], *b = (const unsigned char *)words[j];
            if (scalar(a, b) != myers(a, b)) return 1;
        }
    for (int m = 0; m < 2; m++) {
        int result = 0;
        double start = now();
        for (int r = 0; r < 1000; r++)
            for (int i = 0; i < 16; i++)
                for (int j = 0; j < 16; j++) {
                    const unsigned char *a = (const unsigned char *)words[i],
                                        *b = (const unsigned char *)words[j];
                    result += m ? myers(a, b) : scalar(a, b);
                }
        if (result != 2384000) return 1;
        printf("C %s checksum=%d elapsed_ms=%.4f\n", m ? "Myers-32" : "scalar", result, now() - start);
    }
}
