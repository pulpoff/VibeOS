#!/bin/bash
# check.sh KIND words "question" ...: the DSP's own program on an ARM computer, both units as threads, buffers of exactly the sizes the server
# gives it, under one of the compiler's checkers: align, address, undef or thread.  The files lfm3.bin, draft.bin, lfm3.sgn lie in $LFM_DIR.
# WITHOUT=1: no word with a Latin letter may be written; JUDGE=1: the first word is judged inside.  Only what a computer cannot assemble is replaced (make.py): the kernels by plain C, the prefetch by a check of its addresses.
cd "$(dirname "$0")"; D=${LFM_DIR:-.}; W="-D__hexagon_host__ -std=gnu11 -O2 -g -mcpu=native -ffp-contract=off -fno-strict-aliasing -w"; X=""
case $1 in
align) S="-fsanitize=alignment"; X=alignment; sym=ubsan;;
address) S="-fsanitize=address"; sym=asan;;
undef) S="-fsanitize=undefined,float-cast-overflow -fno-sanitize=alignment,signed-integer-overflow"; X=undefined; sym=ubsan;;
thread) S="-fsanitize=thread"; sym=tsan;;	# expected: sum_calls (a counter both add to before they meet), the start and the end of a call
*) sed -n 2,4p "$0"; exit 2;;
esac
python3 make.py
printf 'extern void touched(const void *p, unsigned n);\nextern void q4_kern8(const s8 *a, const u8 *w, const V *c, const V *e, const V *s, const V *ctl, V *S, int n);\n' > gen/q4_kern8.h
printf '#define q4_kern4 q4_kern8\n#define q4_kern6 q4_kern8\n' > gen/q4_kernn.h
# the meeting of the units in words the thread checker understands
[ $1 = thread ] && sed -E -i.bak 's/__sync_synchronize\(\); came\[u\]\.n = me;/__atomic_store_n(\&came[u].n, me, __ATOMIC_RELEASE);/; s/\(s32\)\(came\[!u\]\.n - me\) < 0/(s32)(__atomic_load_n(\&came[!u].n, __ATOMIC_ACQUIRE) - me) < 0/; s/__sync_synchronize\(\);//g' gen/llm_hvx.h
sed "s/#define F_ static inline __attribute__((unused))/#define F_ static inline __attribute__((unused, always_inline${X:+, no_sanitize(\"$X\")}))/" shim/hvx_hexagon_protos.h > gen/hvx_hexagon_protos.h
cc $W $S -Igen -I. -Ishim -I../../dsp -Dmain=optest_main -c gen/llm_skel.c -o gen/skel.o && cc -O3 -mcpu=native -w -c kern.c -o gen/kern.o && cc $W $S main.c gen/skel.o gen/kern.o ../../engine/tok.c -lm -o gen/run || exit 1
n=$(nm gen/run | grep -c $sym); [ $n -gt 0 ] || { echo "the checker is not in the program"; exit 1; }
echo "$1: $n calls of the checker"; shift; gen/run $D/lfm3.bin $D/draft.bin $D/lfm3.sgn "$@"
