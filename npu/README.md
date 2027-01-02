# vibeos-npu: models on a phone's own chip

A user service behind a socket (`API.md`) that runs language, seeing, hearing and speaking models on the chip a phone has for them. Vibe offers it as
the chat model "This phone" and among each language's speech models and voices, and downloads the models. Nothing that is said to it leaves the phone.

| Phone | Chip | What runs |
|---|---|---|
| POCO X3 NFC (SM7150) | compute DSP, Hexagon v65, both vector units | LFM3-1.7B with its drafter, LFM3-VL-2B (pictures), a FastConformer (hears ten languages), tiny-voca (speaks Russian and English) |

Another phone is one more file: `server/engine.h` is all the server asks of a chip.

## The parts

- `server/`: `main.c` is the service: one process in epoll, two queues (language and pictures; hearing and speaking), in each one request at a time; it puts downloaded models into the chip's
  form (a child process, once) and forks the engine's processes, one for each queue. `prompt.c` turns a chat request into LFM3's own text and its words into actions, `spoken.h`
  reads times and numbers out of the user's words, `picture.c` makes patches of a picture.
  `facts.c` answers questions about the world out of a table instead of out of the model (`facts-file.h`: one look per name, whatever its Russian ending), also one fact behind
  another ("When was the author of Hamlet born?"), and puts what is known about a name beside "Tell me about ...".
- `tools/`: `facts.sh` fetches the lists for that table from Wikidata (CC0), `facts.c` packs them: 1.4 million names, 33 MB, 14 MB compressed. The service reads `facts.tab`
  beside the models or in `/usr/share/vibeos-npu`; the package does not bring it, and without it the model answers alone.
- `engine/`: the models in portable C, integers only. The DSP and a computer give the same bits; `optest.c` holds the check sums of every
  operation. `main.c` runs a model on a computer.
- `speech/`: `hear.c` and `say.c`, the same for hearing and speaking, on common operations (`ops.c`).
- `dsp/`: `engine.c` (the engine behind the server on the POCO), `rpc.h` (our own programs on a Qualcomm DSP from a plain process: loader and calls, no
  daemon), `llm_skel.c`, `hear_skel.c`, `say_skel.c` (the programs that run on the DSP), `llm_hvx.h`, `ops_hvx.h` (their vector operations), `mkq4.py`, `mkq4n.py` (write the kernels
  for the 4-bit products: 72 instruction packets for 16,384 multiply-adds), `ring.h` (reads 1.3 GB in 2.4 s with io_uring).
- `convert/`: LiquidAI's 4-bit GGUF files -> the engine's files, in C, on the phone: about 135 MB of memory. `tables/` holds the order of the words (frequent ones
  first), and the ranges of the eye's inner values on 40 pictures. `hear.c`, `say.c`: ONNX files -> the speech engines' files, each inner value's range
  measured on real speech (`test/measure.c`).
- `test/`: `test-prompt.c` (no model needed), `ask.py` (asks the running service, scores Vibe's test requests), `later.py` (the same behind other questions), `facts.py` (questions about the world), `inside/` (what the two lines were learnt from, and how), `host/check.sh` (the DSP's program on an ARM
  computer under the compiler's memory, alignment and thread checkers).

The weights are not here. LFM3: LFM Open License v1.0, commercial use only below 10 million US dollars of yearly revenue. The FastConformer: CC BY 4.0
(NVIDIA). tiny-voca: Apache-2.0.

## What it does (measured on one POCO X3 NFC, 31 December 2026)

| | |
|---|---|
| writing | with the drafter 39 tokens a second for a Python function, 22 for a recipe, 17 for an explanation, 14 in Russian; without it 12, always the same text |
| energy | without the drafter +700 mW, 63 mJ a token (one Cortex-A76 with a hand-written NEON kernel: 9.1 a second, 147 mJ); with it not measured yet |
| reading | about 40 to 60 tokens a second, slower behind a long text |
| actions | 87 of 91 of Vibe's own test requests get the right one of 32 (English, German, Spanish) |
| plain questions | 28 of 35 left without an action; most of the others are orders with something missing ("Set an alarm for me.") |
| the same behind two or three other questions | 85 of 91 orders right, 28 of 35 plain questions left alone (without the line for orders: 44 and 35) |
| 80 general questions in Russian, 60 in English | 60 right and 8 false, 49 right and 3 false; the others are looked up, or it says that it does not know. Without the two lines and the way through English: 34 right and 36 false, 49 right and 7 false |
| spoken request to spoken answer | an alarm in 2.8 s, 17 x 23 in 1.7 s, with speech recognition and voice on the same DSP |
| a question about a picture | answered in 5 to 6 s: the eye looks for 1.5 s (784 patches), then its 196 rows are read like words; 2.4 s more for the first one, when the model that sees comes in |
| hearing | 10 to 12 times faster than speech: 5 seconds in 0.4 s (0.3 s for a first look while somebody still speaks), a minute in 7 s; the first request 0.3 s more |
| what it gets wrong | 9.8 % of the words in 96 recordings of eight languages (FLEURS; none was used to make it), names and numbers written as figures included; heard once 10.9 %, the original in floating point 10.7 % |
| speaking | the first sound after 0.15 s, 0.17 to 0.27 s while the language model writes; 4.5 seconds of speech in 0.47 s, 0.75 s while it writes |
| a whole conversation by voice, Vibe's own code with recorded questions, without the internet | 2.5 to 2.7 s from the end of the question to the first spoken word (0.65 s more until Vibe is sure that the question is over) |
| first word | 0.2 to 0.9 s after the request; an alarm is set after 1.0 s |
| from nothing to the first answer | about 3 s; 1.2 GB of memory while it runs, none after four quiet minutes |

## What the program does instead of the model

LFM3 chooses the right action well and reads numbers badly ("half past seven" became 07:00, 17 x 23 became 1173). So the server
- reads times out of the user's own words and puts them into the call;
- works out sums of two numbers;
- drops a label the user never said, and maps "mon" to "monday";
- offers 32 everyday actions of 56, each described in one sentence;
- lays down the fixed text of a call, which the model checks in one pass (an alarm: 3 passes);
- does not let it begin a hidden thought nobody asked for (one used up a whole answer, 23 silent seconds), nor end one that never was: that mark was hidden from
  Vibe, and with the next question the whole conversation was read again;
- after a web search that failed, asks for one or two sentences from what the model knows, in the language of the question: it thought aloud about the
  error for half a minute; a look-up that failed is not tried again in the same turn;
- answers again without actions when a mere look-up led by little ("Thank you!" -> the time);
- reads inside the model whether a request is an order and whether a short answer was made up, see below;
- keeps the state behind the list of actions in a file: read once (about 30 s; Vibe has it done when the model is chosen), then 20 ms.

## What the model knows and does not say

LiquidAI's drafter reads what LFM3 holds behind its layers 2, 6, 10, 18 and 22 after every word. We read along: a straight line through these numbers costs nothing
beside a pass of the model. Two such lines lie in `server/lines/`, learnt on a phone from questions written for that (`test/inside/`).

**Is it an order?** (`order.f32`, layer 18, behind the last word of the request.) Asked alone, an order leads plain words by 7 to 12 (natural units). Behind two ordinary
questions and answers it loses about 12: LFM3 then says "the timer is set" and calls nothing, or writes the action's name as text. Single requests never
show it. Inside, the order is still there. Learnt in two languages, the line judges 229 of 230 requests in the third one right. It decides the first word; which action it is
the model tells best without the conversation, so an order is carried out from behind the instructions, unless it leans on what was said before
("call him").

**Has it made that up?** (`truth.f32`, layers 10 and 18, behind the last word of a short answer.) Before it answers, nothing inside tells whether the answer will be right
(as good as a coin within a kind of question). Right behind the answer it does: in kinds of questions it had not seen while learning, the line lets 430 of 496 right
answers pass and 32 of 153 false or invented ones.
It tells invention, not error: "Who wrote The Tin Drum? Vilko Vangheij" is caught, "In which country was Orwell born? England" is not, the model believes that.

Picking the truest of eight answers, written side by side in the rows of one pass, gained nothing (21 better, 22 worse of 292) and is not in here.

## Questions about the world

LFM3 knows in English much of what it gets wrong in Russian ("the Hermitage is in Moscow", "spiders have no legs"). A short question in Russian or English with a question word and
nothing about the user, this phone, today or what was said before is taken out of the conversation: the model writes it in English together with its answer, in a few words,
unseen ("What is the capital of Kenya? Nairobi.").
- If it knows that, it goes on writing in the same breath: the next line is the answer in the user's language. In Russian, pieces of words with Latin letters are
  left out of the choice: "Каир" instead of "Cairo", which the Russian voice cannot read. Signs like Au may stay.
- If it has made that up, the question goes to `web_search`, where the request offers it; without it, or when the search fails, the answer is that it does not know. These
  two sentences are ours.

Question and answer are read into the conversation afterwards, while nobody waits. What remains wrong is what it believes, and the way back into Russian: where it does not know the
word, it takes a wrong one.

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

## Hearing and speaking

`speech/hear.c` is NVIDIA's `stt_multilingual_fastconformer_hybrid_large_pc_blend_eu` (115 million parameters, 17 layers): Belarusian, Croatian, English, French,
German, Italian, Polish, Russian, Spanish and Ukrainian with capitals and punctuation; nobody has to say which, but when it is
known, pieces with letters of other languages are left out (`speech/letters.h`): short Russian sentences came with Ukrainian letters now and then. Weights in 8 bits, everything between them
in 16, every product in two passes of 8 bits. A recording longer than 30 seconds is cut where it is quietest.

What the model hears depends on how the sound falls into its steps of 80 ms ("se an alarm", and half a step later "Set an alarm"); the original does the same.
So a finished sentence is heard twice, half a step apart, on both vector units at once, and the text the model is surer of counts: a tenth fewer wrong
words in 1.2 times the time. Four versions instead of two gain nothing more.

`speech/say.c` is tiny-voca, 4.5 million parameters: a network says how long each sound lasts, how high and how loud, and gives two filters for each 10.7 ms; pulses and
noise go through them. Text becomes the voice's symbols before, in the speech library.

A person who is spoken to does not wait until the language model has written its last word. The model holds both vector units, but after each pass (some 100 ms)
one of them is let go for a moment: whoever waits for it has it for as long as one sentence takes. The sound itself is made without a vector unit
(`test/scalar.sh` checks it), on one of the two hardware threads the model leaves free. The model's text stays the same, a sixth slower while somebody
speaks without a pause.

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
- wrong actions still happen; everything that sends or calls stays behind Vibe's own confirmation card
