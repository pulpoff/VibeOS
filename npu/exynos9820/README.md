# Hearing, answering and speaking on the neural processor of the Galaxy S10e (Exynos 9820)

One service for Vibe with three models: Parakeet TDT 0.6B v3 hears, LFM3-1.7B answers and calls the phone's actions, tiny-voca speaks.
Large products run on the phone's neural processor (NPU), everything else on its two big cores, in integers. It listens on
the socket `/run/vibeos-npu/api` (`../API.md`), starts with the first request, has no network of its own, and ends after five quiet minutes.

| Request | What it does |
|---|---|
| `POST /v1/chat/completions` | LFM3, streamed or whole, with tools |
| `POST /v1/audio/transcriptions` | Parakeet: a WAV file, or raw 16-bit samples at 16 kHz. `language` and `quick` are ignored: it hears the language by itself, and takes as long either way |
| `POST /v1/audio/speech` | tiny-voca: phoneme numbers with their stress to 16-bit samples at 24 kHz. libvibeos-speech makes the phonemes |
| `GET /v1/models` | the chip and its models, as in `../API.md` |

## Measured on one Galaxy S10e (SM-G970F, kernel 7.2.15), 31 December 2026 and 1 January 2027

| | |
|---|---|
| hearing | 5 s of speech in 0.19 s, 30 s in 1.1 s; 5.3 % of the words wrong in 100 Russian recordings (Whisper base, which it replaced: 17 %) |
| speaking | 4.4 s of speech in 0.1 s |
| answering | first word after 0.3 s (short question, instructions kept), 20 word pieces a second on a cool phone, 8 to 13 on a hot one |
| an action, from the text to its doing | timer 1.4 s, torch 1.3 s, alarm 3.3 s |
| Vibe's own test requests | 15 of 21 right in English and German, 14 of 21 in Russian. **Both sets were looked at while the rules below were written, so expect less on new requests** |
| a question about the world, spoken in Russian | 22 of 30 right with the way through English, 14 without; the first word after 3.1 s instead of 0.5 s |
| memory | 2.4 GB while it runs, none after it ends |
| start | 3 to 5 s; the first recording after an installation was understood 3.6 s after it was sent |

**Heat is the limit.** After some minutes of constant use the phone passes 70 °C, the big cores drop from 2.5 to 1.5 GHz, and answers take twice as long.

## Parts

- `serve.c`: the service, one process on epoll and helpers forked before the weights are loaded. No threads, no locks.
- `llm.c`, `ops.c`, `fc.c`: LFM3. A single word is computed by two processes on the two big cores; from 8 rows on, the NPU does the products.
- `hear/`, `speak/`: the recogniser and the voice, whose large matrices the NPU keeps too.
- `nl.c`: products of up to 256 rows with a constant matrix. `m7.c`: our own program on the NPU's Cortex-M7, 670 bytes, that runs the lists `nl.c` writes. `mkruntime.py`
  builds it (needs clang); the result, `runtime.ncp`, is here.
- `vibeos-npu-s10e.socket`, `.service`: started by the first request, without rights or a network of its own. `prepare` runs before the socket opens (the firmware, and
  whether this phone can do it at all) and, as `vibeos-npu-s10e-prepare.service`, before the service (the driver).
- `npu.c`, `sys.c`: the NPU's mailbox and the driver `/dev/npu0` ([linux-beyond0lte pull request 9](https://github.com/pulpoff/linux-beyond0lte/pull/9)).
- `chat.h`, `calls.h`: from a request to LFM3's text and back. `../engine/tok.c`: its words, shared with the other phones' engine.
- It is a service of the system's and not of the user's, as `../data/vibeos-npu.service` is, because only root may open `/dev/npu0`. It does not go through `../server/engine.h`:
  hearing, answering and speaking share one process, one load of weights and the two big cores.

## What the program does instead of the model

Besides times, sums and labels, which it takes from the user's own words as `../server/spoken.h` does:
- A beginning that comes back is kept with the model's state, in memory and in `/var/lib/vibeos-npu-s10e`: the actions (2,200 words), Vibe's rules (1,500) and the date.
  Only the part that changed is read again. What Vibe knows about you is moved behind the date and never goes into a file. Files not used for a month are deleted.
- The state before each answer is kept as well, so a second try or a note costs only itself.
- A Russian question about a fact is translated, answered in English without a Russian letter, and the answer stands behind the question as a note.
- The fixed text of a call is read in one pass instead of being written word by word.
- It is told the dates of the coming week, whom "him" and "her" mean, and what a few everyday Russian words mean.
- An action that does not exist, that repeats the last one, or that would change something after a "How do I ...?" is not carried out.
- Answers that Vibe reads aloud end after three sentences and have no lists.

Whole example conversations in Russian made it worse: it said "done" and did nothing. Translating commands did too: "bluetooth" became a blender.

## Packages

| Package | Download | On the phone | Licence |
|---|---|---|---|
| `vibeos-npu-s10e` | 0.2 MB | 0.4 MB | GPL-3.0-or-later |
| `vibe-stt-parakeet-s10e`: hearing | 324 MB | 379 MB | CC BY 4.0 |
| `vibe-tts-tiny-voca-s10e`: speaking | 27 MB | 37 MB | Apache-2.0; the Russian text's files MIT |
| `vibe-llm-lfm3-s10e`: answering | 1.8 GB | 1.9 GB | LFM Open License 1.0 |

Each model works without the others, and has only its own maker's licence. The engine notices by itself (a dpkg trigger) when one comes, changes or goes.

**On a phone that cannot run them nothing changes.** Vibe takes a model on the chip before any other as soon as its `npu.json` is there, so these files are links to
`/run/vibeos-npu/ready`, which `prepare` makes only on a Galaxy S10e, with the firmware this was made for and a kernel that has the driver. Otherwise Vibe hears and
speaks as before, and `systemctl status vibeos-npu-s10e.socket` says why.

The engine has no `Breaks` and no `Depends` on `vibeos-device-s10e` on purpose. In a simulated installation, with no newer one in the archive, apt met a
`Breaks` by removing the phone's kernel package; a `Depends` would bring the S10e's kernel to any other phone.

## Building, on the phone

```sh
bash build.sh                                          # gcc; out/serve
for m in voice hear lfm3; do MODELS=DIR out/serve --pack $m; done   # as root, once: DIR/voice.pack, hear.pack, lfm3.pack, the matrices as the processor reads them
MODELS=DIR out/serve --rest DIR/hear.rest              # hear.bin without them: 47 MB of 630
bash package.sh models DIR FRONT                       # the three model packages
bash package.sh engine                                 # vibeos-npu-s10e
```

`bash package.sh engine exynos9820-npu.ko` makes one for the phone it is made on, with the driver for its running kernel and without waiting for VibeOS 0.3.3.

The service needs `NPU.bin`, Samsung's firmware. It is not here and may not be passed on: `prepare` copies it from the phone's own vendor partition and checks that it is
the version this was made for: the one LineageOS 20 to 24 have.

## The model files

They are not here either (see `package/LICENCES.md`). `DIR` holds
- `lfm3.bin`: from LiquidAI's 4-bit GGUF, in the form this directory's `llm.c` reads. It was made by `lfm/export/export.py` of pull request 115; whether `../convert` gives
  the same file was not checked.
- `levels.lv`: `make/lfm_round.py`, from LiquidAI's original weights. 4.75 bits a weight, and each rounding error is made up for by the inputs still to come. Simply
  rounded, the same size loses much more (perplexity 12.9 against 11.1; the original has 10.4).
- `hear.bin`: `make/hear/`, then `make/hear_round.py`. `model.py` is Parakeet in plain PyTorch, `calib.py pk` finds the range of every value on ordinary speech, `pack.py pk`
  writes the file in 8 bits (with `WIDE='sub.out|conv3|conv6|wp'`). `fmt.py` prints `hear/fmt.h`.
- `voice-ru.tvq`, `voice-en.tvq`: `make/speak/export.py ru|en OUT`. `TINY_VOCA` names the directory with both models, `TTS_DATA` the one with their word lists.

`lfm_round.py` and `hear_round.py` need recordings of what goes into each matrix while the model reads ordinary text or hears ordinary speech; their first lines say in which
form. **The program that made those recordings is not in this directory yet**, and none of these scripts was run again after being put here.

## The processor, as far as this uses it

- Four memory banks of 256 KB, 16 outputs at a time, 64 inputs a cycle: 1,024 products a cycle at 933 MHz. Measured: 600 to 880 billion products a second, the results equal
  to a plain calculation.
- It has one way to memory, 8.2 GB/s. So a weight must be used for many rows to be worth fetching; for a single row the big cores are as fast.
- Weights are always compressed: a run-length mask and Golomb-Rice codes, one stream for each output and bank. `nl.c` writes both.
- A block's results stay in the banks. The memory controller, a PL330, brings weights and takes results away while the next block runs. Bit 28 of the registers at
  `0x420900 + 4n` gives 16-bit results.
- The engine's queue reads its program only from the Cortex-M7's own memory. The firmware ends a program after 3 to 4 seconds; ours ends itself after one second without
  work and is started again in less than a millisecond.
- A wrong program can jam the queue until the phone restarts, so only root may open the device.
- It is switched off after two quiet seconds. With its driver loaded and the processor off, ten deep sleeps in ten came back, and it calculated correctly after them. The one
  begun while it worked hung, so `s10e-deep` waits until it is off.

## Not done

- German and Spanish answers after an action are sometimes in English.
- A name said in Russian is not found when the contact is written in Latin letters.
- Pictures: the model that sees runs on the POCO only.
- Languages: Parakeet knows 25; only Russian and English were measured, and only they are offered.
- The Galaxy S10 and S10+ have the same chip. Nothing was tried there, so the service does not start on them.
