pime_add_cpp_plugin(pime_pinyin_translate wasm
    SOURCES src/plugin.cpp
    ASSETS assets/pinyin.dict assets/pinyin.full.dict assets/pinyin.full.idx
           assets/pinyin.collocations assets/pinyin.lm)
