#!/usr/bin/env python3
# mkq4.py: writes q4_kern8.h: 8 rows x 32 columns x 64 inputs (two scale groups) of 4-bit weights in 72 packets, both multipliers
# busy in every one (64 packets of products, 8 for the scales).  Loads and nibble splitting sit in the free slots.
import sys
A, B, S = range(0, 8), range(8, 16), range(16, 24)
b, L, H, low, m, X, C = 24, 25, 26, 27, 28, (29, 30), 31
P = []
def group(T, odd):
    init = [f'v{r}=vmem(%[c]++#1)' for r in B] + [f'v{m}=vmem(%[s]++#1)', f'v{C}=vmem(%[e]++#1)'] if not odd else []
    for v in range(4):
        last = odd and v == 3
        for k in range(8):
            i, V = k % 4, (L, H)[k // 4]; r = 4 + 2 * i
            x = [f'v{T[2*i]}.w+=vrmpy(v{V}.ub,r{r}.b)', f'v{T[2*i+1]}.w+=vrmpy(v{V}.ub,r{r+1}.b)', f'r{r+1}:{r}=memd(%[a]++#8)']
            if k == 1: x.append(f'v{b}=vmem(%[w]++#1)')
            elif k == 4: x.append(f'v{L}=vand(v{b},v{low})')
            elif k == 7 and not last: x.append(f'v{H}.ub=vlsr(v{b}.ub,%[four])')
            elif last and k >= 6: x.append(f'v{X[k-6]}.h=vshuffe(v{B[k-6]}.h,v{A[k-6]}.h)')
            elif k in ((2, 6) if not last else (2, 5)): x.append('dcfetch(%[a]+#DIST)')
            elif init: x.append(init.pop(0))
            P.append(x)
    assert not init
group(A, 0); group(B, 1)
for j in range(8):      # the first values of the even group: word j of C in every place (a butterfly network, its settings from a table)
    x = [f'v{S[j]}.w+=vdmpy(v{X[j&1]}.h,v{m}.h):sat']
    if j + 2 < 8: x.append(f'v{X[j&1]}.h=vshuffe(v{B[j+2]}.h,v{A[j+2]}.h)')
    t = H if j < 7 else X[0]
    x += [f'v{t}.tmp=vmem(%[ctl]+#{j-4})', f'v{A[j]}=vdelta(v{C},v{t})']
    if j == 7: x.insert(1, f'v{H}.ub=vlsr(v{b}.ub,%[four])')
    P.append(x)
assert len(P) == 72 and all(len(x) <= 4 for x in P)
pre = [[f'v{S[j]}=vmem(%[S]+#{j-4})'] for j in range(8)] + [[f'v{C}=vmem(%[e]++#1)']] + [[f'v{H}.tmp=vmem(%[ctl]+#{j-4})', f'v{A[j]}=vdelta(v{C},v{H})'] for j in range(8)]
pre += [[f'v{b}=vmem(%[w]++#1)', f'v{low}=vsplat(%[mask])'], [f'r{5+2*i}:{4+2*i}=memd(%[a]++#8)' for i in range(2)], [f'r{5+2*i}:{4+2*i}=memd(%[a]++#8)' for i in range(2, 4)],
        [f'v{L}=vand(v{b},v{low})', f'v{H}.ub=vlsr(v{b}.ub,%[four])'], ['loop0(1f,%[n])']]
k = next(i for i, x in enumerate(pre) if x[0].startswith('r5:4')); pre[k:k+2] = [[f'r{r+1}:{r}=memd(%[a]++#8)'] for r in (4, 6, 8, 10)]
post = [[f'vmem(%[S]+#{j-4})=v{S[j]}'] for j in range(8)]
pk = lambda x, e='': '\t\t"{ ' + '; '.join(x) + ' }' + e + '\\n"\n'
with open((sys.argv[1] + '/' if len(sys.argv) > 1 else '') + 'q4_kern8.h', 'w') as f:
    f.write('/* q4_kern8.h: written by mkq4.py */\n/* a: rows interleaved; w: weights; c: the 8 first values of the sums of each odd group; e: those of the even groups, 8 words in a vector of their own; ctl: settings of the network; s: scales as halfwords, a vector for two groups; S: 8 vectors of sums, added to; n = inputs / 64 */\n'
            '#ifndef Q4DIST\n#define Q4DIST "512"\n#endif\nstatic void q4_kern8(const s8 *a, const u8 *w, const V *c, const V *e, const V *s, const V *ctl, V *S, int n)\n{\n\tS += 4; ctl += 4;\n\tasm volatile(\n')
    body = ''.join(pk(x) for x in pre) + '\t\t".p2align 5\\n1:\\n"\n' + ''.join(pk(x, ':endloop0' if i == 71 else '') for i, x in enumerate(P)) + ''.join(pk(x) for x in post)
    f.write(body.replace('#DIST)', '#" Q4DIST ")'))
    f.write('\t\t: [a] "+r"(a), [w] "+r"(w), [c] "+r"(c), [e] "+r"(e), [s] "+r"(s) : [S] "r"(S), [ctl] "r"(ctl), [n] "r"(n), [four] "r"(4), [mask] "r"(0x0f0f0f0f)\n\t\t: ' + ', '.join(f'"r{i}"' for i in range(4, 12)) + ', ' + ', '.join(f'"v{i}"' for i in range(32)) + ', "lc0", "sa0", "usr", "memory");\n}\n')
