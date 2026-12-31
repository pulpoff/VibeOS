# vibeos-npu-s10e: licences

The program is part of VibeOS: GNU General Public License, version 3 or later. Its source is `npu/exynos9820/` in github.com/pulpoff/vibeos.

A package made with `package.sh` also holds model files, each changed: the weights are rounded to fewer bits and put in this program's own order.

| Files | Made from | Licence |
|---|---|---|
| `lfm3.bin`, part of `npu.pack` | LFM3-1.7B by Liquid AI | LFM Open License v1.0. Commercial use only below 10 million US dollars of yearly revenue. A copy of the licence must go with the files |
| `hear.bin`, part of `npu.pack` | Parakeet TDT 0.6B v3 by NVIDIA | Creative Commons Attribution 4.0 |
| `voice-*.tvq`, part of `npu.pack` | tiny-voca, Copyright 2026 Muhammed Nazeem; tiny-voca-ru, Copyright 2026 Evgeniy Chetvertkov | Apache License 2.0 |
| `stress.txt.gz`, `accent.onnx`, `omograph.onnx`, `omograph_vocab.txt.gz` | ruaccent (Den4ikAI), as tiny-voca-ru has them | MIT License |

**Before such a package is given to anyone else, the texts of these licences must be added to it.** None has been published.

Samsung's firmware, `NPU.bin`, is in no package. The service copies it from the phone's own vendor partition.
