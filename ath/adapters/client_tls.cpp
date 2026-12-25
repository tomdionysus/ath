//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/client_tls.h"

#include <stdexcept>
#include <utility>

namespace ath::adapters {
namespace {

dannan::listen::TlsTuning tuning_of(const dannan::crypto::TlsAlgorithms& algorithms) {
  dannan::listen::TlsTuning out;
  out.groups = algorithms.groups;
  out.signature_algorithms = algorithms.signature_algorithms;
  return out;
}

}  // namespace

dannan::listen::ClientTls tls_to_store_node(const dannan::crypto::TlsAlgorithms& algorithms, std::shared_ptr<dannan::listen::Certificates> own,
                                            std::vector<client::Thumbprint> servers) {
  if (!own) throw std::invalid_argument("a client has a certificate of its own");
  if (servers.empty()) throw std::invalid_argument("a store node is known by its certificate's thumbprint, and none is named");
  dannan::listen::ClientTls out;
  // No chain is checked, since no CA vouches for either end; the thumbprints are, whatever this says.
  out.verify = dannan::listen::ServerVerify::none;
  out.pinned = std::move(servers);
  out.certificate = std::move(own);
  out.minimum = dannan::listen::TlsVersion::tls13;
  out.tuning = tuning_of(algorithms);
  return out;
}

dannan::listen::TlsPolicy tls_for_clients(const dannan::crypto::TlsAlgorithms& algorithms) {
  dannan::listen::TlsPolicy out;
  out.minimum = dannan::listen::TlsVersion::tls13;
  out.client_certificates = dannan::listen::ClientCertificates::optional;
  out.tuning = tuning_of(algorithms);
  return out;
}

}  // namespace ath::adapters
