# vibeos-npu: the socket

A user service, `$XDG_RUNTIME_DIR/vibeos-npu/api`, HTTP/1.1, started by the first request and gone after four quiet minutes. It has no network: what is
said to it stays on the phone. The paths are OpenAI's, so that anything that speaks to such a server can speak to this one.

| | |
|---|---|
| `GET /v1/models` | `{"data": [{"id": "lfm3", "kind": "chat", "ready": true}, ...]}`: what this phone's chip can run, and whether its files are there |
| `POST /v1/chat/completions` | text, tools, pictures (`image_url` with a `data:` address); the answer is streamed |
| `POST /v1/audio/transcriptions?language=ru` | body: 16 kHz, one channel, 16-bit samples (`audio/pcm`); answer: `{"text": "..."}` |
| `POST /v1/audio/speech` | `{"input": "...", "language": "ru", "voice": "female", "speed": 1.0}`; answer: 16-bit samples as they are made, their rate in `X-Rate` |

Models come through the speech library's downloads (`dictate-download.h`) into `~/.local/share/vibeos-dictate/npu/ID/`, each file with its size and
SHA-256; `vibeos-npu-convert` puts them into the chip's own form once, on the phone.
