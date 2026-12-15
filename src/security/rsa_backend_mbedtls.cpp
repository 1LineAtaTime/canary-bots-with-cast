/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "security/rsa_backend.hpp"

#include "lib/logging/logger.hpp"

#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>

#ifndef USE_PRECOMPILED_HEADERS
	#include <array>
	#include <cstddef>
	#include <cstring>
	#include <memory>
	#include <mutex>
	#include <stdexcept>
	#include <string>
	#include <utility>
#endif

namespace {
	constexpr size_t RsaBlockSize = 128;
	constexpr std::array<unsigned char, 10> RsaPersonalization = { 'c', 'a', 'n', 'a', 'r', 'y', '-', 'r', 's', 'a' };
	constexpr std::array<unsigned char, RsaBlockSize> CompromisedDefaultModulus = {
		0x9B, 0x64, 0x69, 0x03, 0xB4, 0x5B, 0x07, 0xAC, 0x95, 0x65, 0x68, 0xD8, 0x73, 0x53, 0xBD, 0x71,
		0x65, 0x13, 0x9D, 0xD7, 0x94, 0x07, 0x03, 0xB0, 0x3E, 0x6D, 0xD0, 0x79, 0x39, 0x96, 0x61, 0xB4,
		0xA8, 0x37, 0xAA, 0x60, 0x56, 0x1D, 0x7C, 0xCB, 0x94, 0x52, 0xFA, 0x00, 0x80, 0x59, 0x49, 0x09,
		0x88, 0x2A, 0xB5, 0xBC, 0xA5, 0x8A, 0x1A, 0x1B, 0x35, 0xF8, 0xB1, 0x05, 0x9B, 0x72, 0xB1, 0x21,
		0x26, 0x11, 0xC6, 0x15, 0x2A, 0xD3, 0xDB, 0xB3, 0xCF, 0xBE, 0xE7, 0xAD, 0xC1, 0x42, 0xA7, 0x5D,
		0x3D, 0x75, 0x97, 0x15, 0x09, 0xC3, 0x21, 0xC5, 0xC2, 0x4A, 0x5B, 0xD5, 0x1F, 0xD4, 0x60, 0xF0,
		0x1B, 0x4E, 0x15, 0xBE, 0xB0, 0xDE, 0x19, 0x30, 0x52, 0x8A, 0x5D, 0x3F, 0x15, 0xC1, 0xE3, 0xCB,
		0xF5, 0xC4, 0x01, 0xD6, 0x77, 0x7E, 0x10, 0xAC, 0xAA, 0xB3, 0x3D, 0xBE, 0x8D, 0x5B, 0x7F, 0xF5
	};

	class MbedTlsRsaError final : public std::runtime_error {
	public:
		using std::runtime_error::runtime_error;
	};

	std::string getMbedTlsError(int result, const char* message) {
		std::array<char, 256> error {};
		mbedtls_strerror(result, error.data(), error.size());
		return fmt::format("{}: {} ({})", message, error.data(), result);
	}

	void checkMbedTls(int result, const char* message) {
		if (result != 0) {
			throw MbedTlsRsaError(getMbedTlsError(result, message));
		}
	}

	void initRsa(mbedtls_rsa_context &rsa) {
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
		mbedtls_rsa_init(&rsa);
#else
		mbedtls_rsa_init(&rsa, MBEDTLS_RSA_PKCS_V15, 0);
#endif
	}

	int setRsaPadding(mbedtls_rsa_context &rsa) {
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
		return mbedtls_rsa_set_padding(&rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
#else
		return 0;
#endif
	}

	int parseKeyFile(mbedtls_pk_context &pk, const std::string &filename, mbedtls_ctr_drbg_context &ctrDrbg) {
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
		return mbedtls_pk_parse_keyfile(&pk, filename.c_str(), nullptr, mbedtls_ctr_drbg_random, &ctrDrbg);
#else
		return mbedtls_pk_parse_keyfile(&pk, filename.c_str(), nullptr);
#endif
	}

	class MbedTlsPk {
	public:
		MbedTlsPk() {
			mbedtls_pk_init(&pk);
		}

		~MbedTlsPk() {
			mbedtls_pk_free(&pk);
		}

		MbedTlsPk(const MbedTlsPk &) = delete;
		void operator=(const MbedTlsPk &) = delete;

		[[nodiscard]] mbedtls_pk_context* get() {
			return &pk;
		}

	private:
		mbedtls_pk_context pk;
	};

	bool hasSafeModulus(const mbedtls_rsa_context &rsa) {
		std::array<unsigned char, RsaBlockSize> modulus {};
		if (mbedtls_rsa_export_raw(
				&rsa,
				modulus.data(), modulus.size(),
				nullptr, 0,
				nullptr, 0,
				nullptr, 0,
				nullptr, 0
			) != 0) {
			return false;
		}
		return modulus != CompromisedDefaultModulus;
	}

	bool isCompromisedPublicKeyFile(const std::string &filename) {
		MbedTlsPk publicPk;
		if (mbedtls_pk_parse_public_keyfile(publicPk.get(), filename.c_str()) != 0 || !mbedtls_pk_can_do(publicPk.get(), MBEDTLS_PK_RSA)) {
			return false;
		}
		const mbedtls_rsa_context* rsa = mbedtls_pk_rsa(*publicPk.get());
		return mbedtls_rsa_get_len(rsa) == RsaBlockSize && !hasSafeModulus(*rsa);
	}

	class MbedTlsRsa {
	public:
		MbedTlsRsa() {
			initRsa(rsa);

			try {
				checkMbedTls(setRsaPadding(rsa), "mbedtls_rsa_set_padding failed");
			} catch (...) {
				mbedtls_rsa_free(&rsa);
				throw;
			}
		}

		~MbedTlsRsa() {
			mbedtls_rsa_free(&rsa);
		}

		MbedTlsRsa(const MbedTlsRsa &) = delete;
		void operator=(const MbedTlsRsa &) = delete;

		[[nodiscard]] mbedtls_rsa_context* get() {
			return &rsa;
		}

	private:
		mbedtls_rsa_context rsa;
	};

	class MbedTlsRawRsaKey {
	public:
		MbedTlsRawRsaKey() {
			initRsa(rsa);

			try {
				checkMbedTls(setRsaPadding(rsa), "mbedtls_rsa_set_padding failed");
			} catch (...) {
				mbedtls_rsa_free(&rsa);
				throw;
			}
		}

		~MbedTlsRawRsaKey() {
			mbedtls_rsa_free(&rsa);
		}

		MbedTlsRawRsaKey(const MbedTlsRawRsaKey &) = delete;
		void operator=(const MbedTlsRawRsaKey &) = delete;

		void loadFrom(const mbedtls_rsa_context &source) {
			if (mbedtls_rsa_get_len(&source) != RsaBlockSize) {
				throw MbedTlsRsaError("RSA key must be 128 bytes");
			}

			checkMbedTls(mbedtls_rsa_copy(&rsa, &source), "mbedtls_rsa_copy failed");
			checkMbedTls(setRsaPadding(rsa), "mbedtls_rsa_set_padding failed");
		}

		[[nodiscard]] int decrypt(const unsigned char* input, unsigned char* output, mbedtls_ctr_drbg_context &ctrDrbg) {
			return mbedtls_rsa_private(&rsa, mbedtls_ctr_drbg_random, &ctrDrbg, input, output);
		}

	private:
		mbedtls_rsa_context rsa;
	};
	class MbedTlsRsaBackend final : public RsaBackend {
	public:
		explicit MbedTlsRsaBackend(Logger &logger) :
			logger(logger) {
			mbedtls_entropy_init(&entropy);
			mbedtls_ctr_drbg_init(&ctrDrbg);

			try {
				checkMbedTls(
					mbedtls_ctr_drbg_seed(&ctrDrbg, mbedtls_entropy_func, &entropy, RsaPersonalization.data(), RsaPersonalization.size()),
					"mbedtls_ctr_drbg_seed failed"
				);
			} catch (...) {
				mbedtls_ctr_drbg_free(&ctrDrbg);
				mbedtls_entropy_free(&entropy);
				throw;
			}
		}

		~MbedTlsRsaBackend() override {
			mbedtls_ctr_drbg_free(&ctrDrbg);
			mbedtls_entropy_free(&entropy);
		}

		bool loadPEM(const std::string &filename) override {
			MbedTlsPk newPk;

			{
				std::scoped_lock lock(mutex);
				if (parseKeyFile(*newPk.get(), filename, ctrDrbg) != 0) {
					if (isCompromisedPublicKeyFile(filename)) {
						logger.error("Refusing unsafe or compromised RSA key from {}", filename);
					}
					return false;
				}
			}

			if (!mbedtls_pk_can_do(newPk.get(), MBEDTLS_PK_RSA)) {
				return false;
			}

			const mbedtls_rsa_context* rsaFromPk = mbedtls_pk_rsa(*newPk.get());
			MbedTlsRsa newRsa;
			if (mbedtls_rsa_copy(newRsa.get(), rsaFromPk) != 0) {
				return false;
			}

			if (mbedtls_rsa_get_len(newRsa.get()) != RsaBlockSize) {
				return false;
			}
			if (!hasSafeModulus(*newRsa.get())) {
				logger.error("Refusing unsafe or compromised RSA key from {}", filename);
				return false;
			}

			try {
				auto newKey = std::make_shared<MbedTlsRawRsaKey>();
				newKey->loadFrom(*newRsa.get());
				setActiveKey(std::move(newKey));
			} catch (const MbedTlsRsaError &) {
				return false;
			}

			return true;
		}

		void decrypt(char* msg) const override {
			std::scoped_lock lock(mutex);
			if (!activeKey) {
				return;
			}

			std::array<unsigned char, RsaBlockSize> out {};
			const auto result = activeKey->decrypt(reinterpret_cast<const unsigned char*>(msg), out.data(), ctrDrbg);
			if (result != 0) {
				logger.error("RSAManager::decrypt: {}", getMbedTlsError(result, "MbedTLS raw RSA decrypt failed"));
				return;
			}

			std::memcpy(msg, out.data(), RsaBlockSize);
		}

	private:
		void setActiveKey(std::shared_ptr<MbedTlsRawRsaKey> newKey) {
			std::scoped_lock lock(mutex);
			activeKey = std::move(newKey);
		}

		Logger &logger;
		mbedtls_entropy_context entropy;
		mutable mbedtls_ctr_drbg_context ctrDrbg;
		std::shared_ptr<MbedTlsRawRsaKey> activeKey;
		mutable std::mutex mutex;
	};
}

std::unique_ptr<RsaBackend> createMbedTlsRsaBackend(Logger &logger) {
	return std::make_unique<MbedTlsRsaBackend>(logger);
}
