# vibeos-npu: the socket

A user service, `$XDG_RUNTIME_DIR/vibeos-npu/api`, HTTP/1.1, started by the first request and gone after four quiet minutes. It has no network: what is
said to it stays on the phone. The paths are OpenAI's, so that anything that speaks to such a server can speak to this one.

| | |
|---|---|
| `GET /v1/models` | `{"chip": "DSP", "data": [{"id": "lfm3", "kind": "chat", "state": "ready"}, ...]}`: what this phone's chip can run. `chip` is empty on a phone it does not know |
| `POST /v1/chat/completions` | text, tools, pictures (`image_url` with a `data:` address); the answer is always streamed. `"max_tokens": 0`: only get ready for the next question with the same instructions and tools |

A model's `state`:

| | |
|---|---|
| `absent` | its files are not on the phone |
| `waiting` | they are, and wait for another one |
| `preparing` | they are put into the chip's own form, `step` of `steps` |
| `ready` | |
| `failed` | that went wrong (the log says why); asking for the list again tries again |

Models come through the speech library's downloads (`speech/src/dictate-download.h`) into `~/.local/share/vibeos-dictate/npu/ID/`, each file with its size
and SHA-256. Whoever has downloaded one asks for the list: that starts the preparation.

An answer that cannot be finished ends with `data: {"error": {"message": ..., "code": "engine"}}`; before a model is there, the status is 503.
