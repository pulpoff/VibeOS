# vibeos-npu: the socket

A user service, `$XDG_RUNTIME_DIR/vibeos-npu/api`, HTTP/1.1, started by the first request and gone after four quiet minutes. It has no network: what is
said to it stays on the phone. The paths are OpenAI's, so that anything that speaks to such a server can speak to this one.

| | |
|---|---|
| `GET /v1/models` | `{"chip": "DSP", "data": [{"id": "lfm3", "kind": "chat", "state": "ready"}, ...]}`: what this phone's chip can run. `chip` is empty on a phone it does not know |
| `POST /v1/audio/transcriptions?language=ru` | the body is the sound itself: 16 bits, low byte first, one channel, 16 kHz, a minute at most. `{"text": ...}`. With the language (a two-letter code) only its own letters come; it may be left out. `&quick=1`: a first look at a sentence that still goes on; without it the sound is heard twice, half a step of the model apart, and the surer text counts |
| `POST /v1/audio/speech` | `{"voice": "ru", "speaker": 0, "speed": 1, "pitch": 0, "tokens": [...], "stress": [...]}`, at most 512 of the voice's own symbols; the answer is the sound as it is made, 16 bits, one channel, 24 kHz, until the connection ends. 413: too much, or it would last longer than 32 seconds |
| `POST /v1/chat/completions` | text, tools, pictures (`image_url` with a `data:` address); the answer is always streamed. `"max_tokens": 0`: only get ready for the next question with the same instructions and tools |

A model's `state`:

| | |
|---|---|
| `absent` | its files are not on the phone |
| `waiting` | they are, and wait for another one |
| `preparing` | they are put into the chip's own form, `step` of `steps` |
| `ready` | |
| `failed` | that went wrong (the log says why); `GET /v1/models?again` tries again |

Hearing and speaking go on while the language model writes. In each of the two, requests are answered in the order they come.

Models come through the speech library's downloads (`speech/src/dictate-download.h`) into `~/.local/share/vibeos-dictate/npu/ID/`, each file with its size
and SHA-256. Whoever has downloaded one asks for the list: that starts the preparation.

An answer that cannot be finished ends with `data: {"error": {"message": ..., "code": "engine"}}`; before a model is there, the status is 503.
