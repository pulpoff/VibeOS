# LFM3 on the DSP of the POCO X3 NFC (SM7150)

An offline language model for Vibe. LiquidAI's LFM3-1.7B runs in integers on the phone's compute DSP (Hexagon v65, both
vector units) behind the usual chat protocol on `http://127.0.0.1:8000/v1`, the address Vibe's "My own server" starts
with. Nothing leaves the phone. **Work in progress: started by hand, not packaged.**

## What it does (measured on one POCO X3 NFC, 31 December 2026)

| | |
|---|---|
| writing | with the drafter 39 tokens a second for a Python function, 22 for a recipe, 17 for an explanation, 14 in Russian; without it 12, always the same text |
| energy | without the drafter +700 mW, 63 mJ a token (one Cortex-A76 with a hand-written NEON kernel: 9.1 a second, 147 mJ); with it not measured yet |
| reading | about 40 to 60 tokens a second, slower behind a long text |
| actions | 87 of 91 of Vibe's own test requests get the right one of 32 (English, German, Spanish) |
| plain questions | 23 of 35 left without an action; the others mostly open a card to confirm or look something up needlessly |
| spoken request to spoken answer | an alarm in 2.8 s, 17 x 23 in 1.7 s, with speech recognition and voice on the same DSP (not in this directory) |
| a question about a picture | answered in 5 to 6 s: the eye looks for 1.5 s (784 patches), then its 196 rows are read like words; 2.4 s more for the first one, when the model that sees comes in |
| first word | 0.2 to 0.9 s after the request; an alarm is set after 1.0 s |
| from nothing to the first answer | about 3 s; 1.2 GB of memory while it runs, none after four quiet minutes |

## Parts

- `engine/`: the model in portable C, integers only. The DSP and a computer give the same bits; `optest.c` holds the check sums
  of every operation. `main.c` runs it on a computer.
- `dsp/`: `llm_skel.c` (the DSP's program), `llm_hvx.h` (its vector operations), `mkq4.py` (writes the kernel for the 4-bit
  products: 72 instruction packets for 16,384 multiply-adds), `mkq4n.py` (the same for 4 and 6 rows), `serve.c` (the server: one process in epoll, two helpers that
  make the DSP calls).
- `engine/signs.c`: makes a 32 MB table of signs from the weights. It names 64 candidates for each word, so 137 MB of the output table
  stay unread (the same words in our two test texts).
- `export/`: makes the 1 GB weights file from LiquidAI's 4-bit GGUF. The weights are not here: LFM Open License v1.0, commercial
  use only below 10 million US dollars of yearly revenue.
- `vibeos-lfm.socket`, `.service`: started by the first question.
- The server looks for its files in `llm/`: `lfm3.bin`, `lfm3.sgn`, `lfm3.draft` and, for pictures, `vl.bin`, `vl.sgn`, `vl.draft`, `eye.bin`. All are made on
  a computer from LiquidAI's GGUF files (`LFM_DIR` = where they lie; `LFM_GGUF`, `LFM_DRAFT` choose the model): `export_tok.py`, `export.py X.bin`, `signs X.bin X.sgn`,
  `export_draft.py X.draft 0.03,0.047,0.064,0.167,0.3`, `export_eye.py eye.bin some.bmp pictures.bmp`.

## What the program does instead of the model

LFM3 chooses the right action well and reads numbers badly ("half past seven" became 07:00, 17 x 23 became 1173). So `serve.c`
- reads times out of the user's own words and puts them into the call;
- works out sums of two numbers;
- drops a label the user never said, and maps "mon" to "monday";
- offers 32 everyday actions of 56, each described in one sentence;
- lays down the fixed text of a call, which the model checks in one pass (an alarm: 3 passes);
- answers again without actions when a mere look-up led by little ("Thank you!" -> the time);
- keeps the state behind the list of actions in a file: read once (about 25 s), then 20 ms.

## The drafter

LiquidAI's DFlash2 guesses the next words of LFM3 from the inside of the big model (`engine/draft.c`, all of it in integers). Each pass drafts a
small tree of 7 words (about 30 ms) and lets the big model check all of them at once: the words that agree are kept, so the text is
exactly the one the big model writes alone. Eight rows cost the memory no more than one, so the check is nearly free. Its word list
is the front of the big model's own output table, ordered so that every word with a Cyrillic letter is in it.

## The eye

LiquidAI's LFM3-VL-2B sees. Its language part has exactly the shape of LFM3-1.7B, so `engine/llm.c` runs it unchanged; its vision encoder is
`engine/eye.c`: 14 layers, 189 million weights in 8 bits, everything in integers (error against floating point 13 to 14 %, the same sentences).
A picture (`image_url` with a `data:` address, as Vibe sends it) is made smaller to at most 192 squares of 32 x 32 pixels, each becomes one row
where a word would stand.

Commands stay with LFM3-1.7B: it picks the right action in 44 of 46 requests, the model that sees in 39. The two take turns in the same memory. The
2.4 s of reading 1.3 GB fall together with the look of the eye, and after 20 quiet seconds the first model comes back by itself.
A user's question about a picture gets an answer and no action. When Vibe sends a picture of an app's screen in the middle of a task, the
actions are on offer and the model thinks first, unseen: 14 to 21 s.

On the DSP the picture's rows lie still in its own memory and the weights stream past: each weight is read once for 128 rows.

## What we learned about this DSP

- At most 1792 MB can be mapped, in an address window of 4 GB in which each buffer lies twice and takes the next power of two: every buffer
  stayed below 128 MB, until we found that every opening of `/dev/fastrpc-cdsp` has a window of its own: buffers made through a second opening
  take room in the first only during a call. The DSP keeps one thread for every Linux process that ever called it: after some twenty it refuses.
- **Lay data out in the order it is read.** Panels 64 or 128 KB apart fall on the same places of the cache and push each other out: the matrix
  with 7680 inputs ran at 80 G products/s; stored sweep by sweep it runs at 155.
- Prefetch everything a loop reads. The scales at the head of a panel, 17 lines of 273, cost a fifth of all time while only the weights were
  asked for.
- What is read again for every panel, and keys and values during attention, belong in the DSP's own memory (256 KB): two units at once keep only
  about half of the 512 KB cache.
- The two units need not meet after every panel. They run freely through their own and meet at the end.
- The last row of a prompt may belong to the other unit, which still adds the last layer to it: `output()` waits for it.
- A prefetch past the end of a buffer brings the program down, and so does writing to a buffer of the call before.
- Asking for more bus speed, the clock governor, a thread that only prefetches and larger pages change nothing.

`test/host/check.sh` runs the DSP's program on an ARM computer under the compiler's memory, alignment and thread checkers.

## Not done

- the drafter does not see the fixed beginning (the list of actions); showing it should save some passes
- reading a long text on the seeing model for the first time takes 28 s, like the other one's actions
- a packaged build: it needs `hexagonrpcd` with unsigned programs allowed (`hexagonrpcd-unsigned.patch`) and clang for Hexagon
- wrong actions still happen; everything that sends or calls stays behind Vibe's own confirmation card
