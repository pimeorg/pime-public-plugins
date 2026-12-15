pime_add_cpp_plugin(pime_pinyin_translate wasm
    SOURCES src/plugin.cpp
    ASSETS assets/pinyin.dict assets/pinyin.pdict assets/pinyin.word.lm
           assets/pinyin.collocations assets/pinyin.lm)
