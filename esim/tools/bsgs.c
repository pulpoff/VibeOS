#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/ec.h>
#include <openssl/bn.h>
#include <openssl/obj_mac.h>

typedef struct { unsigned char x[48]; unsigned char y[48]; int idx; } Pt;
static int flen;
static int cmp_pt(const void *a, const void *b) {
    const Pt *p = a, *q = b;
    int c = memcmp(p->x, q->x, flen);
    if (c) return c;
    return memcmp(p->y, q->y, flen);
}
static Pt *pts; static size_t npts;
static void add_pt(const EC_POINT *p, const EC_GROUP *g, int idx) {
    BIGNUM *x = BN_new(), *y = BN_new();
    EC_POINT_get_affine_coordinates(g, p, x, y, NULL);
    BN_bn2binpad(x, pts[npts].x, flen);
    BN_bn2binpad(y, pts[npts].y, flen);
    pts[npts].idx = idx; npts++;
    BN_free(x); BN_free(y);
}
static int find_pt(const EC_POINT *p, const EC_GROUP *g, int *idx) {
    BIGNUM *x = BN_new(), *y = BN_new();
    EC_POINT_get_affine_coordinates(g, p, x, y, NULL);
    unsigned char xb[48], yb[48];
    BN_bn2binpad(x, xb, flen); BN_bn2binpad(y, yb, flen);
    BN_free(x); BN_free(y);
    size_t lo = 0, hi = npts;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = memcmp(pts[mid].x, xb, flen);
        if (c == 0) c = memcmp(pts[mid].y, yb, flen);
        if (c == 0) { *idx = pts[mid].idx; return 1; }
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return 0;
}
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s <nid> <bits> <xhex> <yhex> <idx> ...\n", argv[0]); return 2; }
    int nid = atoi(argv[1]), bits = atoi(argv[2]);
    EC_GROUP *g = EC_GROUP_new_by_curve_name(nid);
    if (!g) { fprintf(stderr, "no group\n"); return 2; }
    flen = (EC_GROUP_get_degree(g) + 7) / 8;
    int m = 1 << (bits / 2);
    pts = malloc((size_t)m * sizeof(Pt));
    npts = 0;
    EC_POINT *P = EC_POINT_new(g);
    EC_POINT_set_to_infinity(g, P);
    for (int i = 0; i < m; i++) {
        add_pt(P, g, i);
        EC_POINT_add(g, P, P, EC_GROUP_get0_generator(g), NULL);
    }
    qsort(pts, npts, sizeof(Pt), cmp_pt);
    EC_POINT *negmG = EC_POINT_new(g);
    EC_POINT_copy(negmG, P);
    EC_POINT_invert(g, negmG, NULL);
    printf("baby steps %d built\n", m); fflush(stdout);
    for (int a = 3; a + 2 < argc; a += 3) {
        BIGNUM *x = BN_new(), *y = BN_new();
        const char *xs = argv[a], *ys = argv[a+1];
        if (xs[0]=='0' && xs[1]=='x') xs += 2;
        if (ys[0]=='0' && ys[1]=='x') ys += 2;
        BN_hex2bn(&x, xs); BN_hex2bn(&y, ys);
        int idx = atoi(argv[a+2]);
        EC_POINT *Q = EC_POINT_new(g);
        EC_POINT_set_affine_coordinates(g, Q, x, y, NULL);
        int found = 0;
        for (int j = 0; j <= m; j++) {
            int i;
            if (find_pt(Q, g, &i)) {
                long d = (long)i + (long)j * m;
                printf("FOUND idx=%d d=%ld (0x%lx)\n", idx, d, d);
                found = 1; break;
            }
            EC_POINT_add(g, Q, Q, negmG, NULL);
        }
        if (!found) printf("not found idx=%d\n", idx);
        EC_POINT_free(Q); BN_free(x); BN_free(y);
    }
    return 0;
}
