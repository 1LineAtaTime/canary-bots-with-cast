target_sources(
    canary_ut
    PRIVATE rsa_test.cpp rsa_backend_equivalence_test.cpp
)

target_compile_definitions(
    canary_ut
    PRIVATE RSA_TEST_KEY="${CANARY_TEST_PEM}"
            RSA_COMPROMISED_PUBLIC_KEY="${PROJECT_SOURCE_DIR}/tests/fixture/security/compromised-public-key.pem"
)
