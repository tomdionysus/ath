//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The first message each way on a client's connection to a store node (decision 99): which volume the
// client is for, under which capability and in which session, and whether it may go on. Who the client is,
// its certificate says. The readers are parsers of untrusted bytes, and take only what the writers make.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "ath/client/capability.h"
#include "ath/client/message.h"
#include "ath/data/ports.h"

namespace ath::client {

// The longest volume name carried.
inline constexpr size_t volume_name_max = 255;
// The longest hello: until a client is admitted a store node reads nothing longer from it.
inline constexpr size_t hello_max = 1 + 4 + volume_name_max + sizeof(CapabilityId) + sizeof(SessionToken);

struct Hello {
  std::string volume;
  CapabilityId capability{};
  SessionToken session{};
  bool operator==(const Hello&) const = default;
};

// `refused` says no more than that the client may not connect. `unavailable` is of this store node alone
// and for now: it does not serve the volume, or could not read the capability.
enum class Welcome : uint8_t { welcome, refused, unavailable };

// Throws std::invalid_argument for a volume with no name or one too long.
data::Bytes encode(const Hello& hello);
data::Bytes encode(Welcome welcome);
// None for anything encode did not make, another version of the protocol among them.
std::optional<Hello> decode_hello(std::span<const uint8_t> bytes);
std::optional<Welcome> decode_welcome(std::span<const uint8_t> bytes);

}  // namespace ath::client
