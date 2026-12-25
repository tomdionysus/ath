//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Who a store node serves, and what it lets them do (design 4.3, M.34, M.41). What it proves:
//
//   Issuing     under an id drawn here; never one without an end, and one that is root under its
//               directory only where the node may.
//   The proof   a capability altered in any of its terms, moved to another id, or of another volume or
//               key gives a client nothing.
//   Admitting   only the client it was issued to, while it is neither revoked nor ended. Whatever is
//               wrong, the client is told the same, and the log says which it was.
//   A fault     a store that cannot answer refuses nobody.
//   The store   the merged engine gives back what it was given.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ath/adapters/engine_capabilities.h"
#include "ath/client/capabilities.h"
#include "ath/test/fakes/merged_fakes.h"
#include "ath/test/fakes/meta_fakes.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/test/fixtures/crypto_fakes.h"

namespace ath::client {
namespace {

using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using meta::Error;
using meta::Reply;

constexpr std::chrono::seconds deadline{5};

// The capabilities in a map a test may alter, as a node that holds no key may.
class StoreFake final : public CapabilityStore {
 public:
  void issue(IssuedCapability issued, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    const bool made = held.emplace(issued.terms.id, issued).second;
    answer<Nothing>(executor, std::move(done), {made ? Error::none : Error::exists, {}});
  }
  void revoke(CapabilityId id, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    const auto at = held.find(id);
    if (at != held.end()) at->second.revoked = true;
    answer<Nothing>(executor, std::move(done), {at != held.end() ? Error::none : Error::no_entry, {}});
  }
  void find(CapabilityId id, Deadline, Executor executor, meta::Answer<IssuedCapability> done) override {
    const auto at = held.find(id);
    if (at == held.end()) return answer<IssuedCapability>(executor, std::move(done), {Error::no_entry, {}});
    answer<IssuedCapability>(executor, std::move(done), {Error::none, at->second});
  }

  std::map<CapabilityId, IssuedCapability> held;
  bool down = false;

 private:
  template <typename T>
  void answer(const Executor& executor, meta::Answer<T> done, Reply<T> reply) {
    using Answered = Outcome<Reply<T>>;
    dannan::contract::answer_now<Answered>(executor, std::move(done),
                                           down ? Answered::failure(Fault::unavailable, "no store") : Answered::success(std::move(reply)));
  }
};

class Lines : public dannan::status::LogSink {
 public:
  bool enabled(dannan::status::LogLevel) const noexcept override { return true; }
  void write(dannan::status::LogLevel, std::string_view, std::string_view message) override { said.emplace_back(message); }
  std::vector<std::string> said;
};

class CapabilitiesTest : public ::testing::Test {
 protected:
  static constexpr Thumbprint alice{1};
  static constexpr Thumbprint mallory{2};

  static dannan::crypto::Secret key(uint8_t of) { return dannan::crypto::Secret(std::vector<uint8_t>(32, of)); }

  Capabilities over(CapabilityStore& store, uint8_t key_of = 1, const std::string& volume = "media", bool any_user = false) {
    return Capabilities({store, _mac, _entropy, _wall}, key(key_of), volume, any_user, dannan::status::ScopedLogger(_lines, "clients"));
  }

  // One directory, two users and a group, for a minute.
  Capability terms() const {
    Capability out;
    out.root = {5, 6};
    out.uids = {501, 502};
    out.gids = {20};
    out.expires_ms = _wall.unix_ms() + 60'000;
    return out;
  }

  template <typename T, typename Call>
  Outcome<Reply<T>> ask(Call call) {
    std::optional<Outcome<Reply<T>>> got;
    call(_io.get_executor(), [&got](Outcome<Reply<T>> answer) { got = std::move(answer); });
    EXPECT_FALSE(got.has_value()) << "answered inline";
    _io.run();
    _io.restart();
    EXPECT_TRUE(got.has_value());
    return got ? *got : Outcome<Reply<T>>::failure(Fault::failed, "not answered");
  }
  Outcome<Reply<Capability>> issue(Capabilities& by, const Capability& wanted) {
    return ask<Capability>([&](auto executor, auto done) { by.issue(wanted, alice, deadline, executor, done); });
  }
  Outcome<Reply<Capability>> admit(Capabilities& by, const CapabilityId& id, const std::optional<Thumbprint>& certificate = alice) {
    return ask<Capability>([&](auto executor, auto done) { by.admit(id, certificate, deadline, executor, done); });
  }
  // Refused as every client is, and the log says `why`.
  void refused(Capabilities& by, const CapabilityId& id, const std::string& why, const std::optional<Thumbprint>& certificate = alice) {
    _lines->said.clear();
    const auto got = admit(by, id, certificate);
    EXPECT_TRUE(got.ok()) << why;
    EXPECT_EQ(got.value.error, Error::access) << why;
    EXPECT_EQ(got.value.value.root.ino, Capability{}.root.ino) << why;
    ASSERT_EQ(_lines->said.size(), 1u) << why;
    EXPECT_NE(_lines->said[0].find(why), std::string::npos) << _lines->said[0];
  }

  StoreFake _store;
  boost::asio::io_context _io;
  test::WallFake _wall;
  dannan::crypto::openssl::EvpHmac _mac{dannan::crypto::algorithm::sha384};
  dannan::test::SeededEntropy _entropy{7};
  std::shared_ptr<Lines> _lines = std::make_shared<Lines>();
};

TEST_F(CapabilitiesTest, AClientIsAdmittedUnderWhatItWasIssued) {
  Capabilities capabilities = over(_store);
  const Capability wanted = terms();
  const auto first = issue(capabilities, wanted);
  ASSERT_TRUE(first.ok() && first.value.ok());
  const auto second = issue(capabilities, wanted);
  ASSERT_TRUE(second.ok() && second.value.ok());
  // Each under an id of its own, which the asker does not choose.
  EXPECT_NE(first.value.value.id, CapabilityId{});
  EXPECT_NE(first.value.value.id, second.value.value.id);

  // By any node with the cluster's key.
  Capabilities another = over(_store);
  const auto got = admit(another, first.value.value.id);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value.id, first.value.value.id);
  EXPECT_EQ(got.value.value.root.ino, 5u);
  EXPECT_EQ(got.value.value.root.generation, 6u);
  EXPECT_FALSE(got.value.value.read_only);
  EXPECT_EQ(got.value.value.uids, wanted.uids);
  EXPECT_EQ(got.value.value.gids, wanted.gids);
  EXPECT_EQ(got.value.value.expires_ms, wanted.expires_ms);
}

TEST_F(CapabilitiesTest, OneAlteredInAnyTermGivesNothing) {
  Capabilities capabilities = over(_store);
  const CapabilityId id = issue(capabilities, terms()).value.value.id;
  const IssuedCapability honest = _store.held.at(id);
  const std::vector<std::pair<const char*, std::function<void(IssuedCapability&)>>> alterations = {
      {"certificate", [](IssuedCapability& c) { c.certificate = mallory; }},
      {"root", [](IssuedCapability& c) { c.terms.root.ino = 1; }},
      {"generation", [](IssuedCapability& c) { c.terms.root.generation = 7; }},
      {"read only", [](IssuedCapability& c) { c.terms.read_only = true; }},
      {"a user more", [](IssuedCapability& c) { c.terms.uids->insert(503); }},
      {"any user", [](IssuedCapability& c) { c.terms.uids.reset(); }},
      {"no user", [](IssuedCapability& c) { c.terms.uids->clear(); }},
      {"a user made a group",
       [](IssuedCapability& c) {
         c.terms.uids->erase(502);
         c.terms.gids->insert(502);
       }},
      {"any group", [](IssuedCapability& c) { c.terms.gids.reset(); }},
      {"a later end", [](IssuedCapability& c) { c.terms.expires_ms += 1; }},
      {"the proof", [](IssuedCapability& c) { c.proof[47] ^= 1; }},
  };
  for (const auto& [what, alter] : alterations) {
    SCOPED_TRACE(what);
    IssuedCapability altered = honest;
    alter(altered);
    _store.held.at(id) = altered;
    refused(capabilities, id, "proof", altered.certificate);
  }
  _store.held.at(id) = honest;
  EXPECT_TRUE(admit(capabilities, id).value.ok());
}

TEST_F(CapabilitiesTest, OneOfAnotherIdVolumeOrKeyGivesNothing) {
  Capabilities capabilities = over(_store);
  const CapabilityId id = issue(capabilities, terms()).value.value.id;
  // Copied under an id of the copier's choice, with the id it says it has changed to match.
  const CapabilityId copied{9};
  IssuedCapability copy = _store.held.at(id);
  copy.terms.id = copied;
  _store.held.emplace(copied, copy);
  refused(capabilities, copied, "proof");
  // The same key, as if two volumes had been given one.
  Capabilities another_volume = over(_store, 1, "backup");
  refused(another_volume, id, "proof");
  Capabilities another_key = over(_store, 2);
  refused(another_key, id, "proof");
}

TEST_F(CapabilitiesTest, OnlyTheClientItWasIssuedToIsAdmitted) {
  Capabilities capabilities = over(_store);
  const CapabilityId id = issue(capabilities, terms()).value.value.id;
  refused(capabilities, id, "another certificate", mallory);
  refused(capabilities, id, "no certificate", std::nullopt);
  refused(capabilities, CapabilityId{9}, "no such capability");
}

TEST_F(CapabilitiesTest, OneRevokedOrEndedAdmitsNobody) {
  Capabilities capabilities = over(_store);
  const CapabilityId ended = issue(capabilities, terms()).value.value.id;
  const CapabilityId id = issue(capabilities, terms()).value.value.id;
  EXPECT_TRUE(ask<Nothing>([&](auto executor, auto done) { capabilities.revoke(id, deadline, executor, done); }).value.ok());
  refused(capabilities, id, "revoked");
  _wall.advance_us(59'999'000);
  EXPECT_TRUE(admit(capabilities, ended).value.ok());
  _wall.advance_us(1'000);
  refused(capabilities, ended, "ended");
}

TEST_F(CapabilitiesTest, OneThatNeverEndsOrHasEndedIsNotIssued) {
  Capabilities capabilities = over(_store);
  Capability wanted = terms();
  for (const uint64_t end : {uint64_t{0}, _wall.unix_ms()}) {
    wanted.expires_ms = end;
    EXPECT_EQ(issue(capabilities, wanted).value.error, Error::invalid) << end;
  }
  EXPECT_TRUE(_store.held.empty());
}

TEST_F(CapabilitiesTest, OneThatIsRootIsIssuedOnlyWhereTheNodeMay) {  // M.34
  Capability any = terms();
  any.uids.reset();
  Capability superuser = terms();
  superuser.uids = {0, 501};
  Capabilities capabilities = over(_store);
  EXPECT_EQ(issue(capabilities, any).value.error, Error::not_permitted);
  EXPECT_EQ(issue(capabilities, superuser).value.error, Error::not_permitted);
  EXPECT_TRUE(_store.held.empty());

  Capabilities may = over(_store, 1, "media", true);
  const auto issued = issue(may, any);
  ASSERT_TRUE(issued.value.ok());
  EXPECT_TRUE(issue(may, superuser).value.ok());
  // The setting is of issuing: any node serves what was issued.
  EXPECT_TRUE(admit(capabilities, issued.value.value.id).value.ok());
}

TEST_F(CapabilitiesTest, AStoreThatCannotAnswerIsAFaultAndNotARefusal) {
  Capabilities capabilities = over(_store);
  const CapabilityId id = issue(capabilities, terms()).value.value.id;
  _store.down = true;
  EXPECT_EQ(admit(capabilities, id).fault, Fault::unavailable);
  EXPECT_EQ(issue(capabilities, terms()).fault, Fault::unavailable);
}

TEST_F(CapabilitiesTest, NoneAreMadeWithoutAKeyAVolumeOrACodeOfAProofsSize) {
  EXPECT_THROW(Capabilities({_store, _mac, _entropy, _wall}, dannan::crypto::Secret(std::vector<uint8_t>{}), "media", false,
                            dannan::status::ScopedLogger(_lines, "clients")),
               std::invalid_argument);
  EXPECT_THROW(over(_store, 1, ""), std::invalid_argument);
  const dannan::crypto::openssl::EvpHmac shorter{dannan::crypto::algorithm::sha256};
  EXPECT_THROW(Capabilities({_store, shorter, _entropy, _wall}, key(1), "media", false, dannan::status::ScopedLogger(_lines, "clients")),
               std::invalid_argument);
}

TEST_F(CapabilitiesTest, TheEngineGivesBackWhatItWasGiven) {
  using merged::Edit;
  using merged::Engine;
  merged::NodeId node;
  node.bytes.fill(1);
  merged::NodeId author;
  author.bytes.fill(101);
  const merged::Values values;
  const merged::Tree tree{values, merged::tree_form()};
  dagda::heads::MemoryTreeNodeStore nodes;
  test::HeadsFake heads(nodes, merged::founding(tree, nodes, {node}, Edit::Root{0, 0, 0777}, merged::Volume{1 << 20}, 1'000'000'000), node, author, _wall);
  test::PrefixRegister prefixes;
  test::PrefixClaimFake claim{prefixes, node};
  merged::Joining joining{node, claim};
  test::DrawFake draws{42};
  const dannan::contract::Schedule schedule = [](std::chrono::milliseconds, std::function<void()>) {};
  Engine engine(tree, heads, joining, draws.draw(), _io.get_executor(), schedule, _wall, Engine::Limits{4});
  adapters::EngineCapabilities store(engine);
  Capabilities capabilities = over(store);

  const auto root = ask<meta::Attr>([&](auto executor, auto done) { engine.getattr(meta::root_ino, deadline, executor, done); }).value.value;
  Capability wanted = terms();
  wanted.root = {root.ino, root.generation};
  wanted.read_only = true;
  wanted.gids.reset();
  const auto issued = issue(capabilities, wanted);
  ASSERT_TRUE(issued.ok() && issued.value.ok()) << meta::error_name(issued.value.error);
  const auto got = admit(capabilities, issued.value.value.id);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value.root.generation, root.generation);
  EXPECT_TRUE(got.value.value.read_only);
  EXPECT_EQ(got.value.value.uids, wanted.uids);
  EXPECT_FALSE(got.value.value.gids.has_value());
  EXPECT_EQ(got.value.value.expires_ms, wanted.expires_ms);
  refused(capabilities, issued.value.value.id, "another certificate", mallory);
  EXPECT_TRUE(ask<Nothing>([&](auto executor, auto done) { capabilities.revoke(issued.value.value.id, deadline, executor, done); }).value.ok());
  refused(capabilities, issued.value.value.id, "revoked");
}

}  // namespace
}  // namespace ath::client
