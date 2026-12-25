//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// What a client or a store node is in TLS, made for one test: a new key and a certificate signed by
// itself, in the files Dannan reads them from.

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <chrono>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

#include "ath/client/capabilities.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/listen/certificates.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace ath::test {

struct TlsIdentity {
  std::shared_ptr<dannan::listen::Certificates> certificates;
  client::Thumbprint thumbprint{};
};

inline std::string pem_of_key(const dannan::crypto::Secret& der) {
  const uint8_t* at = der.reveal().data();
  const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(d2i_AutoPrivateKey(nullptr, &at, static_cast<long>(der.size())), EVP_PKEY_free);
  const std::unique_ptr<BIO, decltype(&BIO_free)> out(BIO_new(BIO_s_mem()), BIO_free);
  if (!key || PEM_write_bio_PrivateKey(out.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1) throw std::runtime_error("the key is not written");
  char* text = nullptr;
  const long size = BIO_get_mem_data(out.get(), &text);
  return {text, static_cast<size_t>(size)};
}

// Files `name`.crt and `name`.key in `dir`, of the Suite's algorithm unless another is named.
inline TlsIdentity self_signed(const dannan::test::TempDir& dir, const std::string& name,
                               dannan::crypto::AlgorithmId algorithm = dannan::crypto::algorithm::ml_dsa_65) {
  const dannan::crypto::openssl::StandardSuite standard(algorithm);
  const auto& suite = standard.suite();
  const auto key = suite.identity.generate();
  // From 2020, for a hundred years: no test asks when.
  const dannan::crypto::Validity validity{1'577'836'800'000, std::chrono::hours(24 * 365 * 100)};
  const auto certificate = suite.certificates.self_signed(suite.identity, key, name, {}, 1, validity);
  const auto chain_path = dir.path() / (name + ".crt");
  const auto key_path = dir.path() / (name + ".key");
  std::ofstream(chain_path) << certificate.pem();
  std::ofstream(key_path) << pem_of_key(key);

  TlsIdentity out;
  out.certificates = std::make_shared<dannan::listen::Certificates>(dannan::listen::CertificatePaths{chain_path, key_path, {}});
  unsigned int size = 0;
  X509_digest(certificate.native_handle(), EVP_sha256(), out.thumbprint.data(), &size);
  return out;
}

// What every TLS context of the Suite is given.
inline dannan::crypto::TlsAlgorithms suite_algorithms() { return dannan::crypto::openssl::StandardSuite().suite().tls; }

}  // namespace ath::test
