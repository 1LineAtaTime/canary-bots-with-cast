#ifndef USE_PRECOMPILED_HEADERS
	#include <array>
	#include <gtest/gtest.h>
#endif

#include "lib/logging/in_memory_logger.hpp"
#include "security/rsa.hpp"

#ifndef RSA_TEST_KEY
	#error "RSA_TEST_KEY must point to the RSA PEM fixture"
#endif

TEST(RsaIntegrationTest, StartLoadsProvisionedPemAndDecryptsFixedWidthBlock) {
	InMemoryLogger logger;
	RSAManager rsa(logger);

	rsa.start(RSA_TEST_KEY);

	std::array<unsigned char, 128> block {};
	block.back() = 1;
	rsa.decrypt(reinterpret_cast<char*>(block.data()));

	std::array<unsigned char, 128> expected {};
	expected.back() = 1;
	EXPECT_EQ(block, expected);
	EXPECT_TRUE(logger.logs.empty());
}
