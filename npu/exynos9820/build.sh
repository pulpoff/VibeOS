#!/bin/bash
# build.sh: on the Galaxy S10e itself, with gcc. Output in out/: serve and runtime.ncp
set -e; cd "$(dirname "$0")"; O=out; mkdir -p $O
# the S10e's cores do not have every instruction that -mcpu=cortex-a76 uses: ldapr stops the program
F="-std=gnu11 -O3 -march=armv8.2-a+dotprod+fp16+norcpc -mtune=cortex-a76 -ffp-contract=off -fno-math-errno -Wall -Wno-sign-compare -Wno-misleading-indentation -Wno-unused-function"
p=(); o=()
c() { gcc $F $3 -c "$1" -o "$O/$2.o" & p+=($!); o+=("$O/$2.o"); }
c serve.c serve; c llm.c llm; c ops.c ops; c nl.c nl; c npu.c npu; c sys.c sys; c fc.c fc; c ../engine/tok.c tok
# the recogniser and the voice have operations of their own with the same names
R="-Dmaxabs_s16=hear_maxabs_s16 -Dswish_s16=hear_swish_s16 -Dquant_s16_s8=hear_quant_s16_s8"
c hear/engine.c hear "$R"; c hear/ops.c hear_ops "$R"; c speak/tts.c speak "$R"
for i in "${p[@]}"; do wait $i; done
gcc -o $O/serve "${o[@]}" -lm; cp runtime.ncp order.f32 $O/; rm -f $O/*.o
# the program that draws (draw/)
gcc $F -Wno-parentheses -Idraw -I. -o $O/draw draw/draw.c draw/cv.c npu.c sys.c -lm; ls -l $O/serve $O/draw
