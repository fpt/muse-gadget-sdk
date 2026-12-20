set(srcs)
if(CONFIG_MUSE_OPENAI_TTS)
    list(APPEND srcs "openai_tts.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES muse espressif__esp_websocket_client espressif__cjson mbedtls esp-tls esp_psram
)
