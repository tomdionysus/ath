//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The volumes a node knows (decision 109). A volume is a Dagda domain, and its identity is the domain's:
// drawn at random once, by the act that makes the volume, on a node cut off from the rest as on any
// other. Its name is an attribute. So two volumes may bear one name, two sides of a split having each
// made one, and they are two volumes still.

#include <cstdint>
#include <string>
#include <vector>

#include "dagda/domain/domain_id.h"
#include "dannan/contract/completion.h"

namespace ath::volume {

using VolumeId = dagda::domain::DomainId;

// Where a volume's entry in the cluster's catalogue stands, as this node knows it.
enum class State : uint8_t {
  // The catalogue holds none for a volume held here: it was brought by a node that had been away, and
  // waits to be kept or ended. It is served meanwhile.
  no_entry,
  // Made, here or on a node in reach, and not yet agreed. It is served.
  to_be,
  decided,
  // Its end is agreed: it takes nothing and answers nothing.
  ended
};

struct Entry {
  VolumeId id{};
  std::string name;
  State state = State::no_entry;
  bool operator==(const Entry&) const = default;
};

// The cluster's catalogue of volumes. Thread-safe. A completion is posted to the caller's executor.
class Catalogue {
 public:
  using Done = dannan::contract::Done<dannan::contract::Outcome<Entry>>;
  virtual ~Catalogue() = default;

  // Makes a volume and answers it, `to_be`: waits on this node's own durable write and on no other
  // node. It does not look whether the name is taken.
  virtual void make(std::string name, dannan::contract::Deadline deadline, dannan::contract::Executor executor, Done done) = 0;
  // The volumes this node knows, ended ones among them for as long as their ends are kept. Waits on nothing.
  virtual std::vector<Entry> list() const = 0;
  // Ends a volume. Waits on a majority of the catalogue's nodes: refused at once where none is in reach.
  virtual void end(const VolumeId& id, dannan::contract::Deadline deadline, dannan::contract::Executor executor, Done done) = 0;
};

}  // namespace ath::volume
