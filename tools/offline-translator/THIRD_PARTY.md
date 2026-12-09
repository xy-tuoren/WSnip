# Offline translation component

The component includes CTranslate2, Ruy, cpuinfo, cpu_features, spdlog and SentencePiece. Their licenses and the notices for SentencePiece's bundled dependencies are in `licenses/`.

CTranslate2 includes half (Copyright © 2012–2021 Christian Rau), JSON for Modern C++ (Copyright © 2013–2022 Niels Lohmann), and Hedley (Copyright © 2016–2021 Evan Nemerson). spdlog includes fmt (Copyright © 2012–present Victor Zverovich). These libraries are distributed under the following MIT terms. fmt also allows distributing a binary under your own terms without including this license notice.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Models

`InstallModels.ps1` installs models packaged for [Argos Translate](https://github.com/argosopentech/argospm-index). It uses version 1.9 for English–Chinese and version 1.1 for English–Japanese and English–Korean. It retains each pack's upstream `README.md` with its original notices and dataset credits.

The Chinese packs use the original OPUS-MT models by Jörg Tiedemann and Santhosh Thottingal, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). See the [OPUS-MT paper](https://aclanthology.org/2020.eamt-1.61/).
