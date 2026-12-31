#!/usr/bin/env python3
# mkq4n.py: writes q4_kernn.h: the kernel of mkq4.py for 4 and 6 rows.  The inputs keep the layout of eight interleaved rows, the
# first R of each eight are read.  Two groups of 32 inputs take 9 * R packets: both multipliers busy in every one.
import sys
A, B, S = range(0, 8), range(8, 16), range(16, 24)
b, L, H, low, m, X, C = 24, 25, 26, 27, 28, (29, 30), 31

def kernel(R):
    half, P = R // 2, []
    step = lambda i: 8 if i < half - 1 else 32 - 8 * (half - 1)            # past the rows that are not there
    pair = lambda i: f'r{5 + 2 * i}:{4 + 2 * i}=memd(%[a]++#{step(i)})'
    ahead = 1 if R == 4 else 2                                             # how many rows ahead the sums are put together
    # packets of one weight vector: when the next one is loaded and split
    load, split = (0, 2) if R == 4 else (1, 3)
    first = [f'v{B[r]}=vmem(%[c]++#{1 if r < R - 1 else 1 if R == 4 else 3})' for r in range(R)]
    second = [f'v{m}=vmem(%[s]++#1)', f'v{C}=vmem(%[e]++#1)'] + (['%[c]=add(%[c],#512)'] if R == 4 else [])
    for odd in (0, 1):
        T, todo = (A, B)[odd], list((first, second)[odd])
        for v in range(4):
            last = odd and v == 3
            for k in range(R):
                i, V = k % half, (L, H)[k // half]; r = 4 + 2 * i
                x = [f'v{T[2*i]}.w+=vrmpy(v{V}.ub,r{r}.b)', f'v{T[2*i+1]}.w+=vrmpy(v{V}.ub,r{r+1}.b)', pair(i)]
                if k == load: x.append(f'v{b}=vmem(%[w]++#1)')
                elif k == split: x.append(f'v{L}=vand(v{b},v{low})')
                elif k == R - 1 and not last: x.append(f'v{H}.ub=vlsr(v{b}.ub,%[four])')
                elif last and k >= R - ahead: j = k - (R - ahead); x.append(f'v{X[j]}.h=vshuffe(v{B[j]}.h,v{A[j]}.h)')
                elif todo: x.append(todo.pop(0))
                elif R == 6: x.append('dcfetch(%[a]+#512)')
                P.append(x)
        assert not todo, (R, odd, todo)
    for j in range(R):
        x = [f'v{S[j]}.w+=vdmpy(v{X[j&1]}.h,v{m}.h):sat']
        n = j + ahead
        if n < R: x.append(f'v{X[n&1]}.h=vshuffe(v{B[n]}.h,v{A[n]}.h)')
        t = H if j < R - 1 else X[(j + 1) & 1]
        x += [f'v{t}.tmp=vmem(%[ctl]+#{j-4})', f'v{A[j]}=vdelta(v{C},v{t})']
        if j == R - 1: x.insert(1, f'v{H}.ub=vlsr(v{b}.ub,%[four])')
        P.append(x)
    assert len(P) == 9 * R and all(len(x) <= 4 for x in P)
    pre = [[f'v{S[j]}=vmem(%[S]+#{j-4})'] for j in range(R)] + [[f'v{C}=vmem(%[e]++#1)']] + [[f'v{H}.tmp=vmem(%[ctl]+#{j-4})', f'v{A[j]}=vdelta(v{C},v{H})'] for j in range(R)]
    pre += [[f'v{b}=vmem(%[w]++#1)', f'v{low}=vsplat(%[mask])']] + [[pair(i)] for i in range(half)]
    pre += [[f'v{L}=vand(v{b},v{low})', f'v{H}.ub=vlsr(v{b}.ub,%[four])'], ['loop0(1f,%[n])']]
    post = [[f'vmem(%[S]+#{j-4})=v{S[j]}'] for j in range(R)]
    pk = lambda x, e='': '\t\t"{ ' + '; '.join(x) + ' }' + e + '\\n"\n'
    return (f'static void q4_kern{R}(const s8 *a, const u8 *w, const V *c, const V *e, const V *s, const V *ctl, V *S, int n)\n{{\n\tS += 4; ctl += 4;\n\tasm volatile(\n'
        + ''.join(pk(x) for x in pre) + '\t\t".p2align 5\\n1:\\n"\n' + ''.join(pk(x, ':endloop0' if i == len(P) - 1 else '') for i, x in enumerate(P)) + ''.join(pk(x) for x in post)
        + '\t\t: [a] "+r"(a), [w] "+r"(w), [c] "+r"(c), [e] "+r"(e), [s] "+r"(s) : [S] "r"(S), [ctl] "r"(ctl), [n] "r"(n), [four] "r"(4), [mask] "r"(0x0f0f0f0f)\n\t\t: '
        + ', '.join(f'"r{i}"' for i in range(4, 12)) + ', ' + ', '.join(f'"v{i}"' for i in range(32)) + ', "lc0", "sa0", "usr", "memory");\n}\n')

with open((sys.argv[1] + '/' if len(sys.argv) > 1 else '') + 'q4_kernn.h', 'w') as f:
    f.write('/* q4_kernn.h: written by mkq4n.py: q4_kern8 (see there) for the first 4 or 6 of the eight rows */\n' + kernel(4) + kernel(6))
