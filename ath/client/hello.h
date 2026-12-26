//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The first message each way on a client's connection to a store node (decision 99): which volume the
// client is for, by its identity and never by its name (decision 109), under which capability and in
// which session, and whether it may go on and in which founding of the volume's cluster. Who the client
// is, its certificate says. The readers are parsers of untrusted bytes, and take only what the writers
// make.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "ath/client/capability.h"
#include "ath/client/message.h"
#include "ath/data/ports.h"
#include "ath/volume/catalogue.h"

namespace ath::client {

// Every hello's size: until a client is admitted a store node reads nothing longer from it.
inline constexpr size_t hello_size = 1 + sizeof(volume::VolumeId) + sizeof(CapabilityId) + sizeof(SessionToken);

struct Hello {
  volume::VolumeId volume{};
  CapabilityId capability{};
  SessionToken session{};
  bool operator==(const Hello&) const = default;
};

// `refused` says no more than that the client may not connect. `unavailable` is of this store node alone
// and for now: it does not serve the volume, or could not read the capability.
enum class Welcome : uint8_t { welcome, refused, unavailable };

// A founding's id is the hash of a record in lower-case hex; this is longer than any the stack makes.
inline constexpr size_t founding_max = 128;
// The longest answer to a hello: until it is welcomed a client reads nothing longer.
inline constexpr size_t welcome_max = 2 + founding_max;

struct Welcomed {
  Welcome answer = Welcome::unavailable;
  // The id of the founding the store node serves the volume in. A welcome always has one, and the other
  // answers never do.
  std::string founding;
  bool operator==(const Welcomed&) const = default;
};

// Throws std::invalid_argument for the identity of all zeros, which is no volume's.
data::Bytes encode(const Hello& hello);
// Throws std::invalid_argument for a welcome without a founding's id, and for another answer with one.
data::Bytes encode(const Welcomed& welcomed);
// None for anything encode did not make, another version of the protocol among them.
std::optional<Hello> decode_hello(std::span<const uint8_t> bytes);
std::optional<Welcomed> decode_welcome(std::span<const uint8_t> bytes);

}  // namespace ath::client
