# LFM3 on the DSP of the POCO X3 NFC (SM7150)

An offline language model for Vibe. LiquidAI's LFM3-1.7B runs in integers on the phone's compute DSP (Hexagon v65, both
vector units) behind the usual chat protocol on `http://127.0.0.1:8000/v1`, the address Vibe's "My own server" starts
with. Nothing leaves the phone. **Work in progress: started by hand, not packaged.**

## What it does (measured on one POCO X3 NFC, 31 December 2026)

| | |
|---|---|
| writing | 11 to 12 tokens a second; before the last speed-ups +700 mW, 63 mJ a token (one Cortex-A76 with a hand-written NEON kernel: 9.1 a second, 147 mJ) |
| reading | about 40 to 60 tokens a second, slower behind a long text |
| actions | 44 of 45 of Vibe's own test requests get the right one of 32 (English, German, Spanish; every second case of `agent-eval`) |
| plain questions | 11 of 18 left without an action; 4 of the others open a card to confirm, 3 look something up needlessly |
| spoken request to spoken answer | an alarm in 3.6 s, with speech recognition and voice on the same DSP (not in this directory) |
| first word | 0.3 to 0.9 s after the request |
| from nothing to the first answer | about 3 s; 1.2 GB of memory while it runs, none after four quiet minutes |

## Parts

- `engine/`: the model in portable C, integers only. The DSP and a computer give the same bits; `optest.c` holds the check sums
  of every operation. `main.c` runs it on a computer.
- `dsp/`: `llm_skel.c` (the DSP's program), `llm_hvx.h` (its vector operations), `mkq4.py` (writes the kernel for the 4-bit
  products: 72 instruction packets for 16,384 multiply-adds), `serve.c` (the server: one process in epoll, two helpers that
  make the DSP calls).
- `engine/signs.c`: makes a 32 MB table of signs from the weights. It names 64 candidates for each word, so 137 MB of the output table
  stay unread (the same words in our two test texts).
- `export/`: makes the 1 GB weights file from LiquidAI's 4-bit GGUF. The weights are not here: LFM Open License v1.0, commercial
  use only below 10 million US dollars of yearly revenue.
- `vibeos-lfm.socket`, `.service`: started by the first question.

## What the program does instead of the model

LFM3 chooses the right action well and reads numbers badly ("half past seven" became 07:00, 17 x 23 became 1173). So `serve.c`
- reads times out of the user's own words and puts them into the call;
- works out sums of two numbers;
- drops a label the user never said, and maps "mon" to "monday";
- offers 32 everyday actions of 56, each described in one sentence;
- lays down the fixed text of a call, which the model checks in one pass (an alarm: 12 passes for 32 tokens);
- answers again without actions when a mere look-up led by little ("Thank you!" -> the time);
- keeps the state behind the list of actions in a file: read once (about 25 s), then 20 ms.

## What we learned about this DSP

- At most 1792 MB can be mapped. It keeps one thread for every Linux process that ever called it: after some twenty it refuses.
- A table the kernel reads again for every panel belongs in the DSP's own memory: in the cache the passing weights push it out.
- A prefetch past the end of a buffer brings the program down.
- Asking for more bus speed, a thread that only prefetches and larger pages change nothing.

## Not done

- the maker's drafter (DFlash2), which should make writing several times faster
- a packaged build: it needs `hexagonrpcd` with unsigned programs allowed (`hexagonrpcd-unsigned.patch`) and clang for Hexagon
- wrong actions still happen; everything that sends or calls stays behind Vibe's own confirmation card
