//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/adapters/agreed_prefix_claim.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <utility>

#include "ath/merged/claim_form.h"

namespace ath::adapters {
namespace {

using dannan::agree::Bytes;
using dannan::agree::Outcome;
using Done = std::function<void(Outcome)>;

// Runs `start` on `executor` and waits for the outcome it is told. An executor that ended first drops
// what holds the promise, which is a throw and not a wait for ever.
Outcome answered(const dannan::contract::Executor& executor, std::function<void(Done)> start) {
  auto promise = std::make_shared<std::promise<Outcome>>();
  auto outcome = promise->get_future();
  boost::asio::post(executor,
                    [start = std::move(start), promise = std::move(promise)] { start([promise](Outcome told) { promise->set_value(std::move(told)); }); });
  try {
    return outcome.get();
  } catch (const std::future_error&) {
    throw std::runtime_error("a prefix claim was dropped: its executor has stopped");
  }
}

// The prefix a majority was read to hold, or made to; none where the register holds nothing.
std::optional<merged::Prefix> prefix_held(const Outcome& outcome) {
  if (!outcome.committed && !outcome.declined) throw std::runtime_error("a prefix claim had no answer: " + outcome.why);
  if (outcome.values.empty() || !outcome.values.front()) return std::nullopt;
  const auto prefix = merged::decode_claimed_prefix(*outcome.values.front());
  if (!prefix) throw std::runtime_error("a prefix claim's register holds what this version does not read");
  return prefix;
}

}  // namespace

AgreedPrefixClaim::AgreedPrefixClaim(dannan::agree::Registers& registers, merged::NodeId self, dannan::contract::Deadline deadline,
                                     dannan::contract::Executor executor)
    : _registers(registers), _self(self), _deadline(deadline), _executor(std::move(executor)) {}

std::optional<merged::Prefix> AgreedPrefixClaim::claim(uint32_t index, merged::Prefix above) {
  const Bytes own = merged::prefix_claim_name(_self, index);
  const auto read = answered(_executor, [this, own](Done done) { _registers.read(own, _deadline, _executor, std::move(done)); });
  if (const auto given = prefix_held(read)) return given;

  const auto raise = [above](std::optional<Bytes> current) {
    dannan::agree::Changed out;
    const auto highest = current ? merged::decode_claimed_prefix(*current) : std::optional<merged::Prefix>(0);
    // Bytes that do not read back are declined too, and refused by prefix_held, which is given them.
    if (!highest || std::max(*highest, above) >= merged::prefix_max) {
      out.decline = true;
    } else {
      out.values = {merged::encode_claimed_prefix(std::max(*highest, above) + 1)};
    }
    return out;
  };
  const auto raised =
      answered(_executor, [this, raise](Done done) { _registers.change(merged::highest_prefix_name(), raise, _deadline, _executor, std::move(done)); });
  const auto number = prefix_held(raised);
  if (raised.declined) return std::nullopt;

  const auto write = [number](std::optional<Bytes> current) {
    dannan::agree::Changed out;
    if (current) {
      out.decline = true;
    } else {
      out.values = {merged::encode_claimed_prefix(number.value())};
    }
    return out;
  };
  // Made, it holds the number; declined, the prefix another call for this claim wrote first.
  return prefix_held(answered(_executor, [this, own, write](Done done) { _registers.change(own, write, _deadline, _executor, std::move(done)); }));
}

}  // namespace ath::adapters
