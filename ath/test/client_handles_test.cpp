//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Which inodes a client may name, from design 4.3: only those a store node of the cluster gave it, under
// its own capability. Every operation that names an inode is refused without that inode's proof, and a
// proof is good for the one inode, generation and capability it was given for.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ath/client/handles.h"
#include "dannan/crypto/openssl/adapters.h"

namespace ath::client {
namespace {

using meta::InodeRef;

constexpr InodeRef a{5, 6};
constexpr InodeRef b{7, 8};

CapabilityId capability(uint8_t of) {
  CapabilityId id;
  id.fill(of);
  return id;
}

meta::Attr attr_of(const InodeRef& ino) {
  meta::Attr attr;
  attr.ino = ino.ino;
  attr.generation = ino.generation;
  return attr;
}

class HandlesTest : public ::testing::Test {
 protected:
  static dannan::crypto::Secret key(uint8_t of) { return dannan::crypto::Secret(std::vector<uint8_t>(32, of)); }

  // What a store node answers with when it gives `ino`.
  static Proof given(const Handles& handles, const CapabilityId& to, const InodeRef& ino) {
    Response answer;
    answer.result = attr_of(ino);
    handles.prove(to, answer);
    if (answer.proofs.size() != 1) {
      ADD_FAILURE() << "an inode given with " << answer.proofs.size() << " proofs";
      return {};
    }
    return answer.proofs.front();
  }

  static Request asking(Operation operation, std::vector<Proof> proofs) { return {1, 0, 1000, std::move(operation), std::move(proofs)}; }

  dannan::crypto::openssl::EvpHmac _mac{dannan::crypto::algorithm::sha384};
  Handles _handles{_mac, key(1)};
};

struct Named {
  Operation operation;
  std::vector<InodeRef> inodes;
};

// Every operation, and the inodes it names.
std::vector<Named> every_operation() {
  const lock::Holder holder{lock::Kind::flock, 1};
  const lock::Want want{lock::Place(a), holder, 7, {0, 9, lock::Mode::read}};
  return {{Begin{}, {}},
          {Renew{}, {}},
          {End{}, {}},
          {Getattr{a}, {a}},
          {Lookup{a, "x"}, {a}},
          {Readdir{a, 0, 10}, {a}},
          {Readlink{a}, {a}},
          {Make{a, "x", {}, {}}, {a}},
          {Link{a, b, "x", {}}, {a, b}},
          {Unlink{a, "x", {}}, {a}},
          {Rmdir{a, "x", {}}, {a}},
          {Rename{a, "x", b, "y", meta::RenameFlag::none, {}}, {a, b}},
          {Setattr{a, {}, {}}, {a}},
          {Getxattr{a, "user.a", {}}, {a}},
          {Listxattr{a, {}}, {a}},
          {Setxattr{a, "user.a", {1}, meta::XattrFlag::either, {}}, {a}},
          {Removexattr{a, "user.a", {}}, {a}},
          {Hold{a}, {a}},
          {Release{a}, {a}},
          {Statfs{}, {}},
          {Extents{a, 0, 1}, {a}},
          {Get{a, 0, {1}, 0, 1}, {a}},
          {Put{{1}}, {}},
          {Unstage{{1}}, {}},
          {Write{a, 0, {}, 0, 1, {}, {}}, {a}},
          {Append{a, 1, {}, {}, 0, 1, {}}, {a}},
          {Punch{a, 0, 1, {}}, {a}},
          {TakeLock{want, Waits::no}, {a}},
          {InterruptLock{1}, {}},
          {Unlock{lock::Place(a), holder}, {a}},
          {ForgetHolder{lock::Place(a), holder}, {a}},
          {TestLock{want}, {a}},
          {RecordFlush{a}, {a}},
          {ConfirmChange{lock::Place(a), holder}, {a}},
          {LockStands{a, holder}, {a}},
          {TakeOver{lock::Place(a), holder, 7, {}}, {a}},
          {NoteRead{a}, {a}},
          {Seek{a, 0, meta::Seek::data}, {a}},
          {Spread{a, {{0, 1, {1}}}}, {a}}};
}

template <size_t Size>
std::array<uint8_t, Size> filled(uint8_t with) {
  std::array<uint8_t, Size> out;
  out.fill(with);
  return out;
}
SessionToken session(uint8_t of) { return filled<std::tuple_size_v<SessionToken>>(of); }
lock::LeaseId lease(uint8_t of) { return filled<std::tuple_size_v<lock::LeaseId>>(of); }
constexpr lock::Holder flock_1{lock::Kind::flock, 1};

TEST_F(HandlesTest, EveryInodeAnOperationNamesIsKnown) {
  std::set<size_t> seen;
  for (const auto& [operation, inodes] : every_operation()) {
    EXPECT_EQ(inodes_of(operation), inodes) << operation.index();
    seen.insert(operation.index());
  }
  EXPECT_EQ(seen.size(), std::variant_size_v<Operation>);
}

TEST_F(HandlesTest, EveryInodeAnAnswerGivesIsKnown) {
  EXPECT_EQ(inodes_of(Result{attr_of(a)}), std::vector{a});
  EXPECT_EQ(inodes_of(Result{meta::DirPage{{{"x", attr_of(b), 1}, {"y", attr_of(a), 2}}, true}}), (std::vector{b, a}));
  EXPECT_EQ(inodes_of(Result{meta::Appended{attr_of(a), {1}}}), std::vector{a});
  EXPECT_TRUE(inodes_of(Result{Nothing{}}).empty());
  EXPECT_TRUE(inodes_of(Result{data::ExtentRange{}}).empty());
  EXPECT_TRUE(inodes_of(Result{ProvenLease{}}).empty());
  EXPECT_TRUE(inodes_of(Result{TakenOver{}}).empty());
  EXPECT_TRUE(inodes_of(Result{meta::Sought{}}).empty());
}

TEST_F(HandlesTest, AnOperationIsTakenWithTheProofsOfItsInodesAndRefusedWithout) {
  for (const auto& [operation, inodes] : every_operation()) {
    std::vector<Proof> proofs;
    for (const InodeRef& ino : inodes) proofs.push_back(given(_handles, capability(1), ino));
    EXPECT_TRUE(_handles.proven(capability(1), asking(operation, proofs))) << operation.index();

    std::vector<Proof> more = proofs;
    more.push_back(given(_handles, capability(1), a));
    EXPECT_FALSE(_handles.proven(capability(1), asking(operation, more))) << operation.index();
    if (inodes.empty()) continue;
    EXPECT_FALSE(_handles.proven(capability(1), asking(operation, std::vector<Proof>(proofs.size())))) << operation.index();
    proofs.pop_back();
    EXPECT_FALSE(_handles.proven(capability(1), asking(operation, proofs))) << operation.index();
  }
}

TEST_F(HandlesTest, AProofIsOfOneInodeAndOneGeneration) {
  const Proof proof = given(_handles, capability(1), a);
  EXPECT_TRUE(_handles.proven(capability(1), asking(Getattr{a}, {proof})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{{a.ino + 1, a.generation}}, {proof})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{{a.ino, a.generation + 1}}, {proof})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{{a.generation, a.ino}}, {proof})));
}

TEST_F(HandlesTest, EachInodeNeedsItsOwnProof) {
  const Proof of_a = given(_handles, capability(1), a);
  const Proof of_b = given(_handles, capability(1), b);
  const Rename rename{a, "x", b, "y", meta::RenameFlag::none, {}};
  EXPECT_TRUE(_handles.proven(capability(1), asking(rename, {of_a, of_b})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(rename, {of_b, of_a})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(rename, {of_a, of_a})));
}

TEST_F(HandlesTest, AProofGivenUnderOneCapabilityIsNoUseUnderAnother) {
  const Proof proof = given(_handles, capability(1), a);
  EXPECT_FALSE(_handles.proven(capability(2), asking(Getattr{a}, {proof})));
}

TEST_F(HandlesTest, AStoreNodeTakesWhatAnotherOfItsClusterGaveAndNoOther) {
  const Proof proof = given(_handles, capability(1), a);
  EXPECT_TRUE(Handles(_mac, key(1)).proven(capability(1), asking(Getattr{a}, {proof})));
  EXPECT_FALSE(Handles(_mac, key(2)).proven(capability(1), asking(Getattr{a}, {proof})));
}

TEST_F(HandlesTest, AChangedProofIsRefused) {
  const Proof proof = given(_handles, capability(1), a);
  for (const size_t at : {size_t{0}, proof.size() / 2, proof.size() - 1}) {
    Proof changed = proof;
    changed[at] ^= 1;
    EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{a}, {changed}))) << at;
  }
}

TEST_F(HandlesTest, AnInodeOfNoGenerationIsNeverProven) {
  const InodeRef any{a.ino};
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{any}, {given(_handles, capability(1), any)})));
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{any}, {given(_handles, capability(1), a)})));
}

TEST_F(HandlesTest, EveryEntryOfADirectoryIsGivenWithItsProof) {
  Response answer;
  answer.result = meta::DirPage{{{"x", attr_of(b), 1}, {"y", attr_of(a), 2}}, true};
  _handles.prove(capability(1), answer);
  EXPECT_EQ(answer.proofs, (std::vector{given(_handles, capability(1), b), given(_handles, capability(1), a)}));
}

TEST_F(HandlesTest, ALeaseIsProvenToItsOwnSessionAndHolderAndToNoOther) {
  const ProvenLease under = _handles.prove(capability(1), session(2), flock_1, lease(3));
  EXPECT_EQ(under.lease, lease(3));
  EXPECT_TRUE(_handles.proven(capability(1), session(2), flock_1, under));
  EXPECT_FALSE(_handles.proven(capability(4), session(2), flock_1, under));
  EXPECT_FALSE(_handles.proven(capability(1), session(4), flock_1, under));
  EXPECT_FALSE(_handles.proven(capability(1), session(2), {lock::Kind::flock, 2}, under));
  EXPECT_FALSE(_handles.proven(capability(1), session(2), {lock::Kind::record, 1}, under));
  EXPECT_FALSE(_handles.proven(capability(1), session(2), flock_1, {lease(4), under.proof}));
  // Which of them is which is part of what is proven.
  EXPECT_FALSE(_handles.proven(capability(2), session(1), flock_1, under));
  EXPECT_FALSE(_handles.proven(capability(1), session(3), flock_1, {lease(2), under.proof}));
}

TEST_F(HandlesTest, ALeaseWithNoProofOrAChangedOneIsRefused) {
  const ProvenLease under = _handles.prove(capability(1), session(2), flock_1, lease(3));
  EXPECT_FALSE(_handles.proven(capability(1), session(2), flock_1, {under.lease, {}}));
  for (const size_t at : {size_t{0}, under.proof.size() / 2, under.proof.size() - 1}) {
    ProvenLease changed = under;
    changed.proof[at] ^= 1;
    EXPECT_FALSE(_handles.proven(capability(1), session(2), flock_1, changed)) << at;
  }
}

TEST_F(HandlesTest, AStoreNodeTakesALeaseAnotherOfItsClusterProvedAndNoOther) {
  const ProvenLease under = _handles.prove(capability(1), session(2), flock_1, lease(3));
  EXPECT_TRUE(Handles(_mac, key(1)).proven(capability(1), session(2), flock_1, under));
  EXPECT_FALSE(Handles(_mac, key(2)).proven(capability(1), session(2), flock_1, under));
}

TEST_F(HandlesTest, AProofOfAnInodeIsNoneOfALeaseNorTheOtherWay) {
  // The inode's fields are the bytes of the session's name, or of the lease.
  const InodeRef like{0x0202020202020202, 0x0202020202020202};
  const Proof of_inode = given(_handles, capability(1), like);
  EXPECT_FALSE(_handles.proven(capability(1), session(2), flock_1, {lease(2), of_inode}));
  const ProvenLease under = _handles.prove(capability(1), session(2), flock_1, lease(2));
  EXPECT_FALSE(_handles.proven(capability(1), asking(Getattr{like}, {under.proof})));
}

TEST_F(HandlesTest, ACodeOfAnotherSizeAndAnEmptyKeyAreRefused) {
  const dannan::crypto::openssl::EvpHmac shorter{dannan::crypto::algorithm::sha256};
  EXPECT_THROW(Handles(shorter, key(1)), std::invalid_argument);
  EXPECT_THROW(Handles(_mac, dannan::crypto::Secret()), std::invalid_argument);
}

}  // namespace
}  // namespace ath::client
