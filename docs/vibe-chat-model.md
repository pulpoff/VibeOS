# Using another chat model in Vibe

Vibe chats with VibeOS's own model server. That needs no account and there is nothing to set up.

To use another, open Vibe's **Settings**, then **Chat model**, and tap one:

| Vibe chats with | What it asks for |
|---|---|
| This phone | nothing; shown where the phone's own model is installed (below) |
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

## The phone's own model

On a phone whose neural processor VibeOS can use, Vibe can chat with a model that runs there: LFM3 1.7B on the Galaxy
S10e. Nothing Vibe reads leaves the phone, and it answers without a network. Web searches and the weather still need one,
and go where they always do.

It is a small model. It is quick with the phone's own things, such as alarms, calls, messages and settings, and weaker at
facts, so check what matters. It has no address, key or session to set.

It comes in a package of its own, which also hears and speaks on the neural processor. Those two are used as soon as it is
installed, and can be changed in Vibe's **Settings**, under **Language**, **Models**. The chat model stays the one you chose.

A package tells Vibe about its models with a small file, `npu.json`, in the directory where the model would otherwise be:

| Directory in `/usr/share/vibeos-dictate` | What it is |
|---|---|
| `brain` | the chat model |
| `models/NAME-npu-LANGUAGE` | a speech model |
| `voices/LANGUAGE/tiny-voca-npu` | a voice |

`dictate-npu.h` in `speech/src` says what is in it. Only an address on the phone itself is taken.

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

Every 4 questions, the model you are chatting with is sent your latest questions and the old notes, and writes the
notes again. Only your own words are used for this, not Vibe's replies, so the content of a message or web page
that Vibe read to you does not end up in them. The notes are left out while the phone is locked, in private mode on
the speaker, and when the voice is not yours.

In Vibe's settings, under **Conversation**, you can turn **Memory** off, read **What Vibe remembers**, or have it
all forgotten. **Clear conversation** deletes the chat and keeps the notes. You can also edit `memory.txt`.
