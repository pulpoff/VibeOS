# Licences

The program is part of VibeOS: GNU General Public License, version 3 or later.

The model files are in no repository. `package.sh` puts them into packages, each with its maker's licence and a note of what was changed (`*/copyright`): the weights are
rounded to fewer bits and put in this program's own order. Nothing was trained again.

| Package | Made from | Licence | What goes with it |
|---|---|---|---|
| `vibe-llm-lfm3-s10e` | LFM3-1.7B by Liquid AI, Inc. | LFM Open License v1.0. **No commercial use from 10 million US dollars of yearly revenue on** | the licence's text, as it demands |
| `vibe-stt-parakeet-s10e` | Parakeet TDT 0.6B v3 by NVIDIA | Creative Commons Attribution 4.0 | the attribution it asks for |
| `vibe-tts-tiny-voca-s10e` | tiny-voca by Muhammed Nazeem, tiny-voca-ru by Evgeniy Chetvertkov | Apache License 2.0 | tiny-voca-ru's NOTICE |
| the same: `stress.txt.gz`, `accent.onnx`, `omograph.onnx`, `omograph_vocab.txt.gz` | ruaccent by Denis Petrov, as tiny-voca-ru has them | MIT License | the licence's text |

The models were downloaded in December 2026. Their exact revisions were not written down then.

Samsung's firmware, `NPU.bin`, is in no package. The service copies it from the phone's own vendor partition.
