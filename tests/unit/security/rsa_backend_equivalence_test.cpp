#ifndef USE_PRECOMPILED_HEADERS
	#include <array>
	#include <gtest/gtest.h>
	#include <stdexcept>
#endif

#include "lib/logging/in_memory_logger.hpp"
#include "security/rsa.hpp"

#ifndef RSA_TEST_KEY
	#error "RSA_TEST_KEY must point to the test-only RSA PEM fixture"
#endif

#ifndef RSA_COMPROMISED_PUBLIC_KEY
	#error "RSA_COMPROMISED_PUBLIC_KEY must point to the retired repository public key"
#endif

TEST(RsaBackendTest, LoadedPemPreservesLeadingZerosIn128ByteBuffer) {
	InMemoryLogger logger;
	RSAManager rsa(logger);
	rsa.start(RSA_TEST_KEY);

	std::array<unsigned char, 128> block {};
	block.back() = 1;
	rsa.decrypt(reinterpret_cast<char*>(block.data()));

	std::array<unsigned char, 128> expected {};
	expected.back() = 1;
	EXPECT_EQ(block, expected);
}

TEST(RsaBackendTest, DecryptWithoutLoadedKeyKeepsBufferUnchanged) {
	InMemoryLogger logger;
	RSAManager rsa(logger);

	std::array<unsigned char, 128> block {};
	block.back() = 2;
	const auto original = block;
	rsa.decrypt(reinterpret_cast<char*>(block.data()));

	EXPECT_EQ(block, original);
	EXPECT_TRUE(logger.logs.empty());
}

TEST(RsaBackendTest, StartRejectsMissingPemWithoutFallback) {
	InMemoryLogger logger;
	RSAManager rsa(logger);

	EXPECT_THROW(rsa.start("non_existent_key.pem"), std::runtime_error);
	EXPECT_TRUE(logger.logs.empty());
}

TEST(RsaBackendTest, LoadPemFailureKeepsExistingKey) {
	InMemoryLogger logger;
	RSAManager rsa(logger);
	rsa.start(RSA_TEST_KEY);

	std::array<unsigned char, 128> input {};
	input.back() = 2;
	auto expected = input;
	rsa.decrypt(reinterpret_cast<char*>(expected.data()));

	EXPECT_FALSE(rsa.loadPEM("non_existent_key.pem"));

	auto block = input;
	rsa.decrypt(reinterpret_cast<char*>(block.data()));

	EXPECT_EQ(block, expected);
}

TEST(RsaBackendTest, StartRejectsCompromisedRepositoryKey) {
	InMemoryLogger logger;
	RSAManager rsa(logger);

	EXPECT_THROW(rsa.start(RSA_COMPROMISED_PUBLIC_KEY), std::runtime_error);
	ASSERT_EQ(logger.logs.size(), 1u);
	EXPECT_EQ(logger.logs[0].level, "error");
	EXPECT_EQ(logger.logs[0].message, fmt::format("Refusing unsafe or compromised RSA key from {}", RSA_COMPROMISED_PUBLIC_KEY));
}
