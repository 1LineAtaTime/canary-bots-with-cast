target_sources(
    canary_it
    PRIVATE rsa_it.cpp
)

target_compile_definitions(
    canary_it
    PRIVATE RSA_TEST_KEY="${CANARY_TEST_PEM}"
)
