# Third-Party Notices — NoxAudio

NoxAudio itself is licensed under the **MIT License** (see [LICENSE](LICENSE)).  
This file lists the third-party libraries used by NoxAudio and their redistribution requirements.

---

### miniaudio — Public Domain (Unlicense) / MIT-0
Copyright (c) David Reid.  
https://miniaud.io

### stb_vorbis (bundled in miniaudio/extras) — MIT License / Public Domain
Copyright (c) 2017 Sean Barrett.  
https://github.com/nothings/stb

### The Synthesis ToolKit in C++ (STK) — MIT-style License (algorithm port)
Copyright (c) 1995-2023 Perry R. Cook and Gary P. Scavone.  
https://github.com/thestk/stk  
The audio graph's **Flute** node (`src/AudioGraphNodes.cpp`) is a port of STK's `Flute` physical model (`src/Flute.cpp`, `JetTable`, `DelayL`, `OnePole`, `PoleZero`, `ADSR`); no STK files are bundled. STK's licence asks that modifications be sent to its developers (not binding).

### TinyMidiLoader (`tml.h`) — zlib License
Copyright (C) 2017, 2018, 2020 Bernhard Schelling.  
https://github.com/schellingb/TinySoundFont  
Bundled unmodified as `src/ThirdParty/tml.h` (commit a3621a19c6504885cd9583e6e26c35bc954fc8ec); reads Standard MIDI files for `ImportMidi` (`src/Music.cpp`). The zlib licence text is kept at the top of the file.

### Steam Audio — Apache License 2.0 (+ Bundled Third-Party Components)
Copyright (c) Valve Corporation.  
https://valvesoftware.github.io/steam-audio/

*Compliance note:* The Steam Audio binary distribution (`vendors/steamaudio/`) bundles third-party components documented in `vendors/steamaudio/THIRDPARTY.md`, including:
- **Intel Integrated Performance Primitives (IPP)** — *Intel Simplified Software License (October 2022)*: binary-only redistribution permitted without modification; must reproduce the copyright notice and license terms in documentation/materials; no reverse engineering or modification.
- **FFTS** — BSD-3-Clause — Copyright (c) 2012-2013 Anthony M. Blake.
- **PFFFT** — BSD-style — Copyright (c) 2013 Julien Pommier, 2019 Hayati Ayguen, 2020 Dario Mambro, 2004 UCAR.

When distributing binaries that include Steam Audio (`phonon.dll` / `TrueAudioNext.dll` / `GPUUtilities.dll`), ship `vendors/steamaudio/THIRDPARTY.md` (or reproduce its notices) alongside your distribution.

### GLM (OpenGL Mathematics) — MIT License / The Happy Bunny License
Copyright (c) 2005-2026 G-Truc Creation.  
https://github.com/g-truc/glm

### yaml-cpp — MIT License
Copyright (c) 2008-2015 Jesse Beder.  
https://github.com/jbeder/yaml-cpp

---

## Standard License Texts

### MIT License (applies to GLM, yaml-cpp, stb_vorbis)
Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### Apache License 2.0 (applies to Steam Audio)
Licensed under the Apache License, Version 2.0 (the "License"); you may not use these files except in compliance with the License. You may obtain a copy of the License at http://www.apache.org/licenses/LICENSE-2.0. Unless required by applicable law or agreed to in writing, software distributed under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See `vendors/steamaudio/THIRDPARTY.md` for Steam Audio's bundled third-party licenses (Intel IPP, FFTS, PFFFT).
