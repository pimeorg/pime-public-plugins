pime_add_lua_plugin(pime_neural_context
    ASSETS
        assets/jianpin_phrases.tsv
        assets/en_words.tsv
    MODELS
        models/ime_v4_mid36m_q4.imebin
        models/ime_v4_moe32m_q4.imebin
        models/ime_v4_mini14m_q4.imebin)
