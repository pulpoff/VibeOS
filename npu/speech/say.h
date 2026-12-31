/* SPDX-License-Identifier: GPL-3.0-or-later */
// Integer speech synthesis, tiny-voca voices. See say.c. One thread; no allocation after tts_open.
#ifndef TTS_H
#define TTS_H
#include <stddef.h>
#include <stdint.h>
#define TTS_RATE 24000
#define TTS_FRAME 256          // samples per tts_pull
#define TTS_TOKENS 512         // most phonemes in one utterance
struct tts;
size_t tts_size(int frames);   // memory for utterances of up to that many 10.7 ms frames
struct tts*tts_open(const void*voice,size_t len,void*mem,int frames);  // voice and mem 128-byte aligned; 0: not a voice file
void tts_move(void*mem,const void*voice);                      // after either was mapped at a new address
int tts_start(struct tts*,const int16_t*ids,const uint8_t*stress,int n,int voice,float speed,float shift);
int tts_step(struct tts*);     // one slice of the network; 1: call again, 0: tts_pull may start
int tts_frames(const struct tts*);
int tts_pull(struct tts*,int16_t*pcm,float gain);                      // 256 samples; 0 at the end
const int32_t*tts_durations(const struct tts*);
void tts_heads(struct tts*,int frame,int16_t*harm128,int16_t*noise64,float*prosody3);  // for tests: raw filter parameters
#endif
