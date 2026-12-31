# Using another chat model in Vibe

Vibe chats with VibeOS's own model server. That needs no account and there is nothing to set up.

To use another, open Vibe's **Settings**, then **Chat model**, and tap one:

| Vibe chats with | What it asks for |
|---|---|
| This phone | nothing: it downloads its model, 1.3 GB (below). Only where the phone has a chip for it |
| My own server | the address of a computer running `ds4-server` (below) |
| GLM | a Z.ai API key |
| DeepSeek | a DeepSeek API key, then a model |
| OpenAI | an OpenAI API key, then a model |
| Claude | an Anthropic API key |

Your next question goes to the one with the check mark. Each keeps its own key, address and model, so you can go back
and forth. To go back to VibeOS, tap **VibeOS**.

With your own account, what you ask Vibe, and what it reads on the phone to answer, goes to that company, which
bills you for it. The company is never sent the phone's VibeOS device ID. Web searches still go through VibeOS's
server.

For GLM, use a key for Z.ai's standard API, which is billed by use. The GLM Coding Plan has another address and is only
for the tools Z.ai lists, so Vibe does not use it.

## On this phone

Vibe's answers can be made on the phone itself, on the chip it has for that. So far this works on the **POCO X3 NFC**,
with the package `vibeos-npu`; on other phones **This phone** is not in the list.

1. Tap **This phone**, then **Download**. 1.3 GB come from the model's maker (LiquidAI, at huggingface.co), each file
   checked against its known sum. You can go on using the phone; a connection that breaks is made again.
2. It is then put into the form the chip needs, about a minute, and tested. That is all.

<img src="screenshots/vibe-this-phone.png" width="240" alt="Chat model in Vibe's settings: This phone, its two models on the phone, and the connection tested">

It works without the internet, and what you say stays on the phone. Only what needs the internet by itself still asks
for it: a web search, the weather.

The model, LFM3 1.7B, is small. It sets alarms and timers, finds contacts, writes messages for you to confirm and answers short
questions, in English and Russian best. It knows far less than a large model and is sometimes wrong. Vibe's cards still ask
before anything is sent. The first answer after a pause takes about 3 seconds, the next ones less than one.

**Photos** need a second model, 1.7 GB: tap **Photos** there, or the photo button in the conversation. A question
about a photo is answered in 4 to 7 seconds.

Both are under the LFM Open License 1.0: free, for companies with yearly revenue below 10 million US dollars. To take
one off the phone again, tap it and then **Remove**.

## Hearing and speaking on the same chip

The chip can hear and speak for Vibe too, whoever writes the answers. Open **Settings**, **Language**, a language, and tap **Neural processor**:

<img src="screenshots/vibe-speech-chip.png" width="240" alt="A language's models in Vibe's settings: speech recognition and voice, Neural processor chosen for both">

- **Speech recognition**: 461 MB to download, 114 MB on the phone afterwards. One model for German, English, Spanish, French, Italian, Russian and
  Ukrainian, with capitals and punctuation; once it is there it serves all of them, unless you choose another.
- **Voice**: Russian (34 MB) and English (21 MB), a man's or a woman's.

Both take less than half a minute to get ready. What you say stays on the phone, and its processor is free for the rest.

## Ask about a photo

<img src="screenshots/vibe-photo.png" width="240" alt="A photo of planets with the question What is in this picture, and Vibe's answer">

The button beside **Type to Vibe** adds a photo, from the Gallery or just taken. Then type your question or say it. It goes to
the model you chat with; one that does not look at photos says so. Photos are not kept with the conversation.

## DeepSeek V4.1 Flash 1214 on your own Mac

`ds4-server` from [ds4-m1](https://github.com/ivp5/ds4-m1) runs the model on a Mac with an M1 Max and 64 GB.

1. On the Mac, in Terminal, start it and leave it open:

   ```sh
   ~/ds4-m1/m1max/ds4-server --host 0.0.0.0 --port 8000 --ctx 100000 --batched-session 4
   ```

2. On the phone, on the same network, tap **My own server** and type the Mac's address, such as `192.168.1.20`.
   Port 8000 is used if you give none.
3. With more than one phone, tap **Session** and give each its own number. The server then keeps each phone's
   conversation ready, and need not read it again when another phone has asked something in between.

`--batched-session 4` is how many conversations the server keeps at once; each takes memory on the Mac. The server has
to tell them apart by the `prompt_cache_key` Vibe sends, the session's number. With one phone, leave
`--batched-session` out if yours does not.

`ds4-server` has no password, and what Vibe reads goes to it unencrypted, so do this only on a network you trust.
Otherwise start it without `--host`, which keeps it to the Mac itself, and reach it through a tunnel or an HTTPS proxy
of your own; a proxy's address and key can be typed in the same places.

## Testing the connection

**Test connection** asks the server the way Vibe does, and shows four results:

| Result | What was checked |
|---|---|
| Server | something answers at the address, and takes the key |
| Model | it is a model server, and has the model Vibe is to use |
| Replies | a short question is answered piece by piece, in the protocol Vibe reads, up to its end |
| Uses the phone's tools | the model calls a tool when asked to, which Vibe needs to call, write or look things up |

Only fixed test words are sent, nothing of yours. With a company's model, the test costs a few tokens.

## The coding agent

The coding agent that writes your apps is separate: choose it in Vibe's settings, under **Development**, once Vibe
Dev mode is on.

## What Vibe remembers

Both stay on the phone, in `~/.local/share/vibeos-dictate/`, readable by you only:

| File | What it is |
|---|---|
| `conversation.json` | the chat itself, up to the last 200 exchanges |
| `memory.txt` | short notes about you, a line each |

Change the chat model and the new one is given the last 12 exchanges and the notes, so the conversation goes on.

Every 4 questions, the model you are chatting with (not the one on the phone) is sent your latest questions and the old notes, and writes the
notes again. Only your own words are used for this, not Vibe's replies, so the content of a message or web page
that Vibe read to you does not end up in them. The notes are left out while the phone is locked, in private mode on
the speaker, and when the voice is not yours.

In Vibe's settings, under **Conversation**, you can turn **Memory** off, read **What Vibe remembers**, or have it
all forgotten. **Clear conversation** deletes the chat and keeps the notes. You can also edit `memory.txt`.
