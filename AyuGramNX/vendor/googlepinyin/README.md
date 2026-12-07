# Google Pinyin IME

The pinyin decoding engine from the Android Open Source Project
(`packages/inputmethods/PinyinIME`), as carried by Qt Virtual Keyboard
(`src/plugins/pinyin/3rdparty/pinyin`, branch `dev`). `share/`, `include/`
and `data/dict_pinyin.dat` are unmodified upstream files.

Qt's copy reads the dictionary through `QFile` (its patch 0004).
`compat/QFile` is a small stand-in over stdio, so the upstream sources build
without Qt. `share/dictbuilder.cpp` is the host-side dictionary builder and is
not compiled into the console build.

Licence: Apache License 2.0 — see `NOTICE`.
Copyright (C) 2009 The Android Open Source Project.
