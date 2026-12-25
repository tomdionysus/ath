//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The TLS of a client's connection to a store node, at each end (decisions 96 and 99): TLS 1.3 with the
// Suite's algorithms and nothing accepted beside them. Neither end checks a chain: the client knows its
// store nodes by the thumbprints of their certificates, and a store node knows a client by its own.

#include <memory>
#include <vector>

#include "ath/client/capabilities.h"
#include "dannan/crypto/suite.h"
#include "dannan/listen/certificates.h"
#include "dannan/listen/connector.h"

namespace ath::adapters {

// The client's end: it shows `own`, and goes on only with a server whose certificate is one of `servers`.
// Throws std::invalid_argument when `own` or `servers` is empty: either end would then be anyone.
dannan::listen::ClientTls tls_to_store_node(const dannan::crypto::TlsAlgorithms& algorithms, std::shared_ptr<dannan::listen::Certificates> own,
                                            std::vector<client::Thumbprint> servers);

// The store node's end: it asks for a certificate, and hands up the connection whatever it is shown, for
// the capability to be checked against it.
dannan::listen::TlsPolicy tls_for_clients(const dannan::crypto::TlsAlgorithms& algorithms);

}  // namespace ath::adapters
