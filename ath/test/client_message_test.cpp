//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The client protocol's messages (ath/client/message.h): every field of every message arrives as it was
// sent; another version, a cut message, one with more after it, a value outside its kind and one past its
// bound are refused; and a name too long for any filesystem is carried, for the engine to refuse. Each
// refusal is of a message shown to be taken without the fault.

#include <gtest/gtest.h>

#include <algorithm>
#include <utility>

#include "ath/client/message.h"

namespace ath::client {
namespace {

using data::Bytes;

HeadClock clock_of(uint8_t author, uint64_t sequence) {
  dagda::heads::NodeId id;
  id.bytes.fill(author);
  return HeadClock{{id, sequence}};
}

meta::Caller caller() { return {1000, 1001, {4, 27}}; }
data::PieceRef piece() { return {Bytes(data::piece_name_size, 7), Bytes(33, 8), 4096}; }
lock::Want want() { return {lock::Place({12, 13}, "name"), {lock::Kind::flock, 14}, 15, {16, 17, lock::Mode::write}}; }
ProvenLease under() {
  ProvenLease out;
  out.lease.fill(21);
  out.proof.fill(22);
  return out;
}
meta::Attr attr() { return {2, 3, meta::Type::directory, 0750, 4, 5, 6, 7, 8, 9, -10, 11, 12}; }

// As many proofs, each unlike the others.
std::vector<Proof> proofs(size_t count) {
  std::vector<Proof> out(count);
  for (size_t i = 0; i < count; ++i) out[i].fill(static_cast<uint8_t>(i + 1));
  return out;
}

// A message as it is sent, with a proof for each inode it names.
Bytes encoded(Request request) {
  request.proofs = proofs(inodes_of(request.operation).size());
  return encode(request);
}
Bytes encoded(Response response) {
  response.proofs = proofs(inodes_of(response.result).size());
  return encode(response);
}

// `operation` as the other side reads it.
template <typename T>
T sent(T operation) {
  const auto got = decode_request(encoded(Request{41, 43, 5000, std::move(operation)}));
  if (!got || !std::holds_alternative<T>(got->operation)) {
    ADD_FAILURE() << "the request was not taken";
    return T{};
  }
  EXPECT_EQ(got->number, 41u);
  EXPECT_EQ(got->slot, 43u);
  EXPECT_EQ(got->within_ms, 5000u);
  EXPECT_EQ(got->proofs, proofs(inodes_of(got->operation).size()));
  return std::get<T>(got->operation);
}

template <typename T>
T answered(T result) {
  const auto got = decode_response(encoded(Response{42, Fault::none, meta::Error::none, clock_of(1, 2), std::move(result)}));
  if (!got || !std::holds_alternative<T>(got->result)) {
    ADD_FAILURE() << "the answer was not taken";
    return T{};
  }
  EXPECT_EQ(got->number, 42u);
  EXPECT_EQ(got->seen, clock_of(1, 2));
  EXPECT_EQ(got->proofs, proofs(inodes_of(got->result).size()));
  return std::get<T>(got->result);
}

bool taken(Operation operation) { return decode_request(encoded(Request{1, 0, 1, std::move(operation)})).has_value(); }

void expect_caller(const meta::Caller& got) {
  EXPECT_EQ(got.uid, 1000u);
  EXPECT_EQ(got.gid, 1001u);
  EXPECT_EQ(got.groups, (std::vector<uint32_t>{4, 27}));
}

void expect_want(const lock::Want& got) {
  EXPECT_EQ(got.place, want().place);
  EXPECT_EQ(got.holder, want().holder);
  EXPECT_EQ(got.pid, 15u);
  EXPECT_EQ(got.range, want().range);
}

TEST(ClientMessage, ASessionsMessagesArriveWhole) {
  SessionToken token{};
  token.fill(9);
  const auto begin = sent(Begin{token, clock_of(3, 4)});
  EXPECT_EQ(begin.session, token);
  EXPECT_EQ(begin.seen, clock_of(3, 4));
  sent(Renew{});
  sent(End{});
}

TEST(ClientMessage, TheNamespacesRequestsArriveWhole) {
  const meta::InodeRef a{5, 6};
  const meta::InodeRef b{7, 8};
  EXPECT_EQ(sent(Getattr{a}).ino, a);
  const auto lookup = sent(Lookup{a, "x"});
  EXPECT_EQ(lookup.parent, a);
  EXPECT_EQ(lookup.name, "x");
  const auto readdir = sent(Readdir{a, 9, 10});
  EXPECT_EQ(readdir.dir, a);
  EXPECT_EQ(readdir.after, 9u);
  EXPECT_EQ(readdir.max, 10u);
  EXPECT_EQ(sent(Readlink{a}).ino, a);

  const auto make = sent(Make{a, "n", {meta::Type::symlink, 0640, 11, "to", 027}, caller()});
  EXPECT_EQ(make.node.umask, 027u);
  EXPECT_EQ(make.parent, a);
  EXPECT_EQ(make.name, "n");
  EXPECT_EQ(make.node.type, meta::Type::symlink);
  EXPECT_EQ(make.node.mode, 0640u);
  EXPECT_EQ(make.node.rdev, 11u);
  EXPECT_EQ(make.node.target, "to");
  expect_caller(make.caller);

  const auto link = sent(Link{a, b, "l", caller()});
  EXPECT_EQ(link.ino, a);
  EXPECT_EQ(link.parent, b);
  EXPECT_EQ(link.name, "l");
  expect_caller(link.caller);
  const auto unlink = sent(Unlink{a, "u", caller()});
  EXPECT_EQ(unlink.parent, a);
  EXPECT_EQ(unlink.name, "u");
  expect_caller(unlink.caller);
  const auto rmdir = sent(Rmdir{a, "r", caller()});
  EXPECT_EQ(rmdir.parent, a);
  EXPECT_EQ(rmdir.name, "r");
  expect_caller(rmdir.caller);
  const auto rename = sent(Rename{a, "from", b, "to", meta::RenameFlag::exchange, caller()});
  EXPECT_EQ(rename.parent, a);
  EXPECT_EQ(rename.name, "from");
  EXPECT_EQ(rename.new_parent, b);
  EXPECT_EQ(rename.new_name, "to");
  EXPECT_EQ(rename.flag, meta::RenameFlag::exchange);
  expect_caller(rename.caller);
  EXPECT_EQ(sent(Hold{a}).ino, a);
  EXPECT_EQ(sent(Release{a}).ino, a);
  sent(Statfs{});
}

TEST(ClientMessage, AttributeRequestsArriveWhole) {
  const meta::InodeRef a{5, 6};
  meta::SetAttr set;
  set.mode = 0600;
  set.gid = 3;
  set.size = 77;
  set.atime = {meta::TimeSet::Kind::now, 0};
  set.mtime = {meta::TimeSet::Kind::given, -5};
  const auto setattr = sent(Setattr{a, set, caller()});
  EXPECT_EQ(setattr.ino, a);
  EXPECT_EQ(setattr.set.mode, 0600u);
  EXPECT_EQ(setattr.set.uid, std::nullopt);
  EXPECT_EQ(setattr.set.gid, 3u);
  EXPECT_EQ(setattr.set.size, 77u);
  EXPECT_EQ(setattr.set.atime.kind, meta::TimeSet::Kind::now);
  EXPECT_EQ(setattr.set.mtime.kind, meta::TimeSet::Kind::given);
  EXPECT_EQ(setattr.set.mtime.ns, -5);
  expect_caller(setattr.caller);
  set.uid = 2;
  EXPECT_EQ(sent(Setattr{a, set, caller()}).set.uid, 2u);

  const auto get = sent(Getxattr{a, "user.a", caller()});
  EXPECT_EQ(get.ino, a);
  EXPECT_EQ(get.name, "user.a");
  expect_caller(get.caller);
  const auto list = sent(Listxattr{a, caller()});
  EXPECT_EQ(list.ino, a);
  expect_caller(list.caller);
  const auto put = sent(Setxattr{a, "user.b", {1, 0, 2}, meta::XattrFlag::replace, caller()});
  EXPECT_EQ(put.ino, a);
  EXPECT_EQ(put.name, "user.b");
  EXPECT_EQ(put.value, (Bytes{1, 0, 2}));
  EXPECT_EQ(put.flag, meta::XattrFlag::replace);
  expect_caller(put.caller);
  const auto remove = sent(Removexattr{a, "user.c", caller()});
  EXPECT_EQ(remove.ino, a);
  EXPECT_EQ(remove.name, "user.c");
  expect_caller(remove.caller);
}

TEST(ClientMessage, FileDataRequestsArriveWhole) {
  const meta::InodeRef a{5, 6};
  const auto extents = sent(Extents{a, 7, 8});
  EXPECT_EQ(extents.ino, a);
  EXPECT_EQ(extents.offset, 7u);
  EXPECT_EQ(extents.length, 8u);
  const auto get = sent(Get{a, 9, {1, 2}, 10, 11});
  EXPECT_EQ(get.file, a);
  EXPECT_EQ(get.at, 9u);
  EXPECT_EQ(get.object, (Bytes{1, 2}));
  EXPECT_EQ(get.offset, 10u);
  EXPECT_EQ(get.length, 11u);
  EXPECT_EQ(sent(Put{{3, 4, 5}}).bytes, (Bytes{3, 4, 5}));
  EXPECT_EQ(sent(Unstage{{6}}).object, (Bytes{6}));

  auto write = sent(Write{a, 12, piece(), 13, 14, caller(), std::nullopt});
  EXPECT_EQ(write.ino, a);
  EXPECT_EQ(write.offset, 12u);
  EXPECT_EQ(write.piece, piece());
  EXPECT_EQ(write.piece_offset, 13u);
  EXPECT_EQ(write.length, 14u);
  expect_caller(write.caller);
  EXPECT_EQ(write.first_sent, std::nullopt);
  // An empty clock is one sent again by a client that had seen nothing, and not a first sending.
  EXPECT_EQ(sent(Write{a, 12, piece(), 13, 14, caller(), HeadClock{}}).first_sent, HeadClock{});
  EXPECT_EQ(sent(Write{a, 12, piece(), 13, 14, caller(), clock_of(2, 9)}).first_sent, clock_of(2, 9));

  const auto append = sent(Append{a, 15, {16}, piece(), 17, 18, caller()});
  EXPECT_EQ(append.ino, a);
  EXPECT_EQ(append.sequence, 15u);
  EXPECT_EQ(append.group, (Bytes{16}));
  EXPECT_EQ(append.piece, piece());
  EXPECT_EQ(append.piece_offset, 17u);
  EXPECT_EQ(append.length, 18u);
  expect_caller(append.caller);
  const auto punch = sent(Punch{a, 19, 20, caller()});
  EXPECT_EQ(punch.ino, a);
  EXPECT_EQ(punch.offset, 19u);
  EXPECT_EQ(punch.length, 20u);
  expect_caller(punch.caller);
}

TEST(ClientMessage, AReadNotedArrivesWhole) { EXPECT_EQ(sent(NoteRead{{30, 31}}).ino, (meta::InodeRef{30, 31})); }

TEST(ClientMessage, ASeekArrivesWhole) {
  const auto seek = sent(Seek{{30, 31}, 32, meta::Seek::hole});
  EXPECT_EQ(seek.ino, (meta::InodeRef{30, 31}));
  EXPECT_EQ(seek.offset, 32u);
  EXPECT_EQ(seek.what, meta::Seek::hole);
  EXPECT_FALSE(taken(Seek{{30, 31}, 32, meta::Seek{2}}));
  EXPECT_EQ(answered(meta::Sought{33, true}), (meta::Sought{33, true}));
  EXPECT_EQ(answered(meta::Sought{data::max_file_size, false}), (meta::Sought{data::max_file_size, false}));
  EXPECT_FALSE(decode_response(encode(Response{1, Fault::none, meta::Error::none, {}, meta::Sought{data::max_file_size + 1, true}})));
}

TEST(ClientMessage, AWaitForCopiesArrivesWholeAndWithinItsBounds) {
  const std::vector<Spread::Piece> pieces{{7, 8, {9, 10}}, {0, 1, {11}}};
  const auto spread = sent(Spread{{30, 31}, pieces});
  EXPECT_EQ(spread.file, (meta::InodeRef{30, 31}));
  EXPECT_EQ(spread.pieces, pieces);
  const auto of = [](Spread::Piece piece) { return Spread{{1, 1}, {std::move(piece)}}; };
  EXPECT_FALSE(taken(Spread{{1, 1}, {}}));
  EXPECT_TRUE(taken(Spread{{1, 1}, std::vector<Spread::Piece>(data::spread_pieces_max, {0, 1, {1}})}));
  EXPECT_FALSE(taken(Spread{{1, 1}, std::vector<Spread::Piece>(data::spread_pieces_max + 1, {0, 1, {1}})}));
  EXPECT_FALSE(taken(of({0, 0, {1}})));
  EXPECT_TRUE(taken(of({0, piece_max, {1}})));
  EXPECT_FALSE(taken(of({0, piece_max + 1, {1}})));
  EXPECT_TRUE(taken(of({data::max_file_size - 1, 1, {1}})));
  EXPECT_FALSE(taken(of({data::max_file_size, 1, {1}})));
  EXPECT_FALSE(taken(of({UINT64_MAX, 1, {1}})));
  EXPECT_FALSE(taken(of({0, 1, {}})));
  EXPECT_FALSE(taken(of({0, 1, Bytes(data::max_object_id_size + 1, 1)})));
}

TEST(ClientMessage, LockRequestsArriveWhole) {
  const auto take = sent(TakeLock{want(), Waits::for_ever});
  expect_want(take.want);
  EXPECT_EQ(take.waits, Waits::for_ever);
  EXPECT_EQ(sent(InterruptLock{21}).request, 21u);
  const auto unlock = sent(Unlock{want().place, want().holder, 22, 23});
  EXPECT_EQ(unlock.place, want().place);
  EXPECT_EQ(unlock.holder, want().holder);
  EXPECT_EQ(unlock.first, 22u);
  EXPECT_EQ(unlock.last, 23u);
  const auto forget = sent(ForgetHolder{want().place, want().holder});
  EXPECT_EQ(forget.place, want().place);
  EXPECT_EQ(forget.holder, want().holder);
  expect_want(sent(TestLock{want()}).want);
  EXPECT_EQ(sent(RecordFlush{{24, 25}}).file, (meta::InodeRef{24, 25}));
  const auto confirm = sent(ConfirmChange{want().place, want().holder});
  EXPECT_EQ(confirm.place, want().place);
  EXPECT_EQ(confirm.holder, want().holder);
  const auto stands = sent(LockStands{{26, 27}, want().holder});
  EXPECT_EQ(stands.file, (meta::InodeRef{26, 27}));
  EXPECT_EQ(stands.holder, want().holder);
  const auto over = sent(TakeOver{want().place, want().holder, 28, under()});
  EXPECT_EQ(over.place, want().place);
  EXPECT_EQ(over.holder, want().holder);
  EXPECT_EQ(over.pid, 28u);
  EXPECT_EQ(over.under, under());
}

TEST(ClientMessage, AnswersArriveWhole) {
  answered(Nothing{});
  EXPECT_EQ(answered(attr()), attr());
  const auto page = answered(meta::DirPage{{{"a", attr(), 3}, {"b", attr(), 4}}, true});
  ASSERT_EQ(page.entries.size(), 2u);
  EXPECT_EQ(page.entries[0].name, "a");
  EXPECT_EQ(page.entries[1].attr, attr());
  EXPECT_EQ(page.entries[1].cookie, 4u);
  EXPECT_TRUE(page.end);
  EXPECT_EQ(answered(std::string("target")), "target");
  EXPECT_EQ(answered(Bytes{1, 2}), (Bytes{1, 2}));
  EXPECT_EQ(answered(std::vector<std::string>{"user.a", "user.b"}), (std::vector<std::string>{"user.a", "user.b"}));
  const auto statfs = answered(meta::StatFs{5, 6, 7, {8, 9}});
  EXPECT_EQ(statfs.quota, (meta::Quota{8, 9}));
  EXPECT_EQ(statfs.inodes, 5u);
  EXPECT_EQ(statfs.bytes, 6u);
  EXPECT_EQ(statfs.max_name, 7u);
  const data::ExtentRange range{100, {{0, 10, piece(), 1}, {20, 10, piece(), 2}}};
  EXPECT_EQ(answered(range), range);
  const auto appended = answered(meta::Appended{attr(), {9}});
  EXPECT_EQ(appended.attr, attr());
  EXPECT_EQ(appended.group, (Bytes{9}));
  EXPECT_EQ(answered(piece()), piece());
  EXPECT_EQ(answered(Tested{}).blocking, std::nullopt);
  const Blocking blocking{70, {1, 2, lock::Mode::write}};
  EXPECT_EQ(answered(Tested{blocking}).blocking, blocking);
  EXPECT_EQ(answered(under()), under());
  const lock::Ranges ranges{{0, 9, lock::Mode::read}, {10, 19, lock::Mode::write}, {30, lock::last_byte, lock::Mode::write}};
  const auto over = answered(TakenOver{under(), ranges});
  EXPECT_EQ(over.under, under());
  EXPECT_EQ(over.ranges, ranges);
}

TEST(ClientMessage, WhatAHolderIsFoundToHoldIsSomethingInOrderAndApart) {
  using enum lock::Mode;
  const auto takes = [](lock::Ranges ranges) {
    return decode_response(encoded(Response{1, Fault::none, meta::Error::none, {}, TakenOver{under(), std::move(ranges)}})).has_value();
  };
  EXPECT_TRUE(takes({{0, 9, write}, {11, 19, write}}));
  EXPECT_TRUE(takes({{0, 9, write}, {10, 19, read}}));
  EXPECT_FALSE(takes({}));
  EXPECT_FALSE(takes({{0, 9, write}, {10, 19, write}}));
  EXPECT_FALSE(takes({{0, 9, write}, {9, 19, read}}));
  EXPECT_FALSE(takes({{11, 19, write}, {0, 9, write}}));
  EXPECT_FALSE(takes({{9, 0, write}}));
  EXPECT_FALSE(takes({{0, lock::last_byte + 1, write}}));
  EXPECT_FALSE(takes({{0, 9, lock::Mode{3}}}));
}

TEST(ClientMessage, AnAnswerHasRoomForTheMostRangesTaken) {
  const Bytes answer = encoded(Response{1, Fault::none, meta::Error::none, {}, TakenOver{under(), {{0, 9, lock::Mode::read}}}});
  ASSERT_TRUE(decode_response(answer));
  const lock::Range range;
  EXPECT_LE(answer.size() + ranges_max * (sizeof(range.first) + sizeof(range.last) + sizeof(range.mode)), response_max);
}

TEST(ClientMessage, ACutTakeOverOrOneWithMoreAfterItIsRefused) {
  const Bytes request = encoded(Request{1, 0, 2, TakeOver{want().place, want().holder, 28, under()}});
  const Bytes response = encoded(Response{1, Fault::none, meta::Error::none, {}, TakenOver{under(), {{0, 9, lock::Mode::read}}}});
  ASSERT_TRUE(decode_request(request));
  ASSERT_TRUE(decode_response(response));
  // The place, the holder, the process, the lease and its proof are all there to be cut.
  EXPECT_GT(request.size(), 2 * sizeof(Proof) + sizeof(lock::LeaseId));
  EXPECT_GT(response.size(), sizeof(Proof) + sizeof(lock::LeaseId));
  for (size_t length = 0; length < request.size(); ++length) EXPECT_FALSE(decode_request(std::span(request).first(length))) << length;
  for (size_t length = 0; length < response.size(); ++length) EXPECT_FALSE(decode_response(std::span(response).first(length))) << length;
  Bytes longer = request;
  longer.push_back(0);
  EXPECT_FALSE(decode_request(longer));
  longer = response;
  longer.push_back(0);
  EXPECT_FALSE(decode_response(longer));
}

TEST(ClientMessage, ATakeOverOfNoFileOrOfNoHolderIsRefused) {
  const TakeOver whole{want().place, want().holder, 28, under()};
  EXPECT_TRUE(taken(whole));
  TakeOver wrong = whole;
  wrong.place.inode.generation = 0;
  EXPECT_FALSE(taken(wrong));
  wrong = whole;
  wrong.place.name = "a/b";
  EXPECT_FALSE(taken(wrong));
  wrong.place.name = std::string(meta::name_max + 1, 'a');
  EXPECT_FALSE(taken(wrong));
  wrong = whole;
  wrong.holder.kind = lock::Kind{3};
  EXPECT_FALSE(taken(wrong));
}

TEST(ClientMessage, AnAnswerThatIsNoSuccessCarriesNoResult) {
  const auto refused = decode_response(encoded(Response{1, Fault::none, meta::Error::not_empty, clock_of(1, 2), attr()}));
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->error, meta::Error::not_empty);
  EXPECT_EQ(refused->seen, clock_of(1, 2));
  EXPECT_TRUE(std::holds_alternative<Nothing>(refused->result));
  const auto undecided = decode_response(encoded(Response{1, Fault::timed_out, meta::Error::none, {}, attr()}));
  ASSERT_TRUE(undecided);
  EXPECT_EQ(undecided->fault, Fault::timed_out);
  EXPECT_TRUE(std::holds_alternative<Nothing>(undecided->result));
}

TEST(ClientMessage, AnotherVersionIsRefused) {
  Bytes request = encoded(Request{1, 0, 2, Getattr{{3, 4}}});
  Bytes response = encoded(Response{1, Fault::none, meta::Error::none, {}, attr()});
  ASSERT_TRUE(decode_request(request));
  ASSERT_TRUE(decode_response(response));
  request[0] = response[0] = protocol_version + 1;
  EXPECT_FALSE(decode_request(request));
  EXPECT_FALSE(decode_response(response));
}

TEST(ClientMessage, ACutMessageOrOneWithMoreAfterItIsRefused) {
  const Bytes request = encoded(Request{1, 0, 2, Write{{3, 4}, 5, piece(), 6, 7, caller(), clock_of(1, 2)}});
  const Bytes response = encoded(Response{1, Fault::none, meta::Error::none, clock_of(1, 2), data::ExtentRange{9, {{0, 9, piece(), 0}}}});
  ASSERT_TRUE(decode_request(request));
  ASSERT_TRUE(decode_response(response));
  for (size_t length = 0; length < request.size(); ++length) EXPECT_FALSE(decode_request(std::span(request).first(length))) << length;
  for (size_t length = 0; length < response.size(); ++length) EXPECT_FALSE(decode_response(std::span(response).first(length))) << length;
  Bytes longer = request;
  longer.push_back(0);
  EXPECT_FALSE(decode_request(longer));
  longer = response;
  longer.push_back(0);
  EXPECT_FALSE(decode_response(longer));
}

TEST(ClientMessage, AnOperationOrAnswerOfNoKnownKindIsRefused) {
  // The kind follows the version, the number and, in a request, the slot and the time to answer in.
  Bytes request = encoded(Request{1, 0, 2, Statfs{}});
  ASSERT_TRUE(decode_request(request));
  ASSERT_EQ(request.size(), 18u);
  request[17] = static_cast<uint8_t>(std::variant_size_v<Operation>);
  EXPECT_FALSE(decode_request(request));
  // And in an answer the fault, the error and the clock, here an empty one.
  Bytes response = encoded(Response{1, Fault::none, meta::Error::none, {}, Nothing{}});
  ASSERT_TRUE(decode_response(response));
  ASSERT_EQ(response.size(), 16u);
  response[15] = static_cast<uint8_t>(std::variant_size_v<Result>);
  EXPECT_FALSE(decode_response(response));
}

TEST(ClientMessage, AValueOutsideItsKindIsRefused) {
  const auto make = [](meta::Type type) { return Make{{1, 1}, "n", {type, 0644, 0, ""}, {}}; };
  EXPECT_TRUE(taken(make(meta::Type::block_device)));
  EXPECT_FALSE(taken(make(meta::Type{0})));
  EXPECT_FALSE(taken(make(meta::Type{8})));
  const auto rename = [](meta::RenameFlag flag) { return Rename{{1, 1}, "a", {1, 1}, "b", flag, {}}; };
  EXPECT_TRUE(taken(rename(meta::RenameFlag::whiteout)));
  EXPECT_FALSE(taken(rename(meta::RenameFlag{4})));
  EXPECT_TRUE(taken(TakeLock{want(), Waits::for_ever}));
  EXPECT_FALSE(taken(TakeLock{want(), Waits{3}}));
  lock::Want wrong = want();
  wrong.range.mode = lock::Mode{3};
  EXPECT_FALSE(taken(TakeLock{wrong, Waits::no}));
  wrong = want();
  wrong.holder.kind = lock::Kind{0};
  EXPECT_FALSE(taken(TakeLock{wrong, Waits::no}));

  Response response{1, Fault::cancelled, meta::Error::none, {}, Nothing{}};
  EXPECT_TRUE(decode_response(encode(response)));
  response.fault = Fault{static_cast<uint8_t>(static_cast<uint8_t>(Fault::cancelled) + 1)};
  EXPECT_FALSE(decode_response(encode(response)));
  response.fault = Fault::none;
  response.error = meta::error_last;
  EXPECT_TRUE(decode_response(encode(response)));
  response.error = meta::Error{static_cast<uint8_t>(static_cast<uint8_t>(meta::error_last) + 1)};
  EXPECT_FALSE(decode_response(encode(response)));
}

TEST(ClientMessage, ALockOnNoFileOrOnNoRangeIsRefused) {
  EXPECT_TRUE(taken(TestLock{want()}));
  lock::Want wrong = want();
  wrong.place.inode.generation = 0;
  EXPECT_FALSE(taken(TestLock{wrong}));
  wrong = want();
  wrong.place.name = "a/b";
  EXPECT_FALSE(taken(TestLock{wrong}));
  wrong = want();
  wrong.range = {5, 4, lock::Mode::read};
  EXPECT_FALSE(taken(TestLock{wrong}));
  wrong.range = {5, lock::last_byte + 1, lock::Mode::read};
  EXPECT_FALSE(taken(TestLock{wrong}));
  EXPECT_TRUE(taken(Unlock{want().place, want().holder, 5, 5}));
  EXPECT_FALSE(taken(Unlock{want().place, want().holder, 5, 4}));
}

TEST(ClientMessage, APieceIsNamedAsPiecesAre) {
  const auto write = [](data::PieceRef ref) { return Write{{1, 1}, 0, std::move(ref), 0, 1, {}, std::nullopt}; };
  EXPECT_TRUE(taken(write(piece())));
  data::PieceRef wrong = piece();
  wrong.name.pop_back();
  EXPECT_FALSE(taken(write(wrong)));
  wrong = piece();
  wrong.object.clear();
  EXPECT_FALSE(taken(write(wrong)));
  wrong.object.assign(data::max_object_id_size + 1, 1);
  EXPECT_FALSE(taken(write(wrong)));
  wrong = piece();
  wrong.size = 0;
  EXPECT_FALSE(taken(write(wrong)));
  EXPECT_TRUE(taken(Unstage{Bytes(data::max_object_id_size, 1)}));
  EXPECT_FALSE(taken(Unstage{{}}));
  EXPECT_FALSE(taken(Put{{}}));
}

TEST(ClientMessage, WhatIsPastItsBoundIsRefusedAndTheLongestIsTaken) {
  // Longer than any filesystem's name, and carried: the engine answers name_too_long.
  EXPECT_TRUE(taken(Lookup{{1, 1}, std::string(text_max, 'a')}));
  EXPECT_FALSE(taken(Lookup{{1, 1}, std::string(text_max + 1, 'a')}));
  EXPECT_TRUE(taken(Setxattr{{1, 1}, "user.a", Bytes(meta::xattr_value_max, 1), meta::XattrFlag::either, {}}));
  EXPECT_FALSE(taken(Setxattr{{1, 1}, "user.a", Bytes(meta::xattr_value_max + 1, 1), meta::XattrFlag::either, {}}));
  EXPECT_TRUE(taken(Listxattr{{1, 1}, {0, 0, std::vector<uint32_t>(groups_max, 1)}}));
  EXPECT_FALSE(taken(Listxattr{{1, 1}, {0, 0, std::vector<uint32_t>(groups_max + 1, 1)}}));
  EXPECT_TRUE(taken(Get{{1, 1}, 0, {1}, 0, piece_max}));
  EXPECT_FALSE(taken(Get{{1, 1}, 0, {1}, 0, piece_max + 1}));
  EXPECT_TRUE(taken(Put{Bytes(piece_max, 1)}));
  EXPECT_FALSE(taken(Put{Bytes(piece_max + 1, 1)}));
  EXPECT_LE(encoded(Request{1, 0, 1, Put{Bytes(piece_max, 1)}}).size(), request_max);
}

TEST(ClientMessage, ARequestInNoSlotOfASessionsIsRefused) {
  EXPECT_TRUE(decode_request(encoded(Request{1, slots_max - 1, 1, Statfs{}})));
  EXPECT_FALSE(decode_request(encoded(Request{1, slots_max, 1, Statfs{}})));
}

TEST(ClientMessage, AClockHasOneOrder) {
  HeadClock two = clock_of(1, 5);
  two.merge(clock_of(2, 6));
  const Bytes request = encoded(Request{1, 0, 1, Begin{{}, two}});
  ASSERT_TRUE(decode_request(request));
  // The clock is the message's last: its two entries, each an author and a sequence, change places.
  Bytes turned = request;
  constexpr size_t entry = sizeof(dagda::heads::NodeId::bytes) + sizeof(uint64_t);
  ASSERT_GT(turned.size(), 2 * entry);
  std::rotate(turned.end() - 2 * entry, turned.end() - entry, turned.end());
  ASSERT_NE(turned, request);
  EXPECT_FALSE(decode_request(turned));
}

TEST(ClientMessage, AnExtentOutOfItsPlaceIsRefused) {
  const auto answer = [](std::vector<data::Extent> extents) {
    return decode_response(encoded(Response{1, Fault::none, meta::Error::none, {}, data::ExtentRange{100, std::move(extents)}})).has_value();
  };
  EXPECT_TRUE(answer({{0, 10, piece(), 0}, {10, 10, piece(), 4086}}));
  EXPECT_FALSE(answer({{0, 10, piece(), 0}, {9, 10, piece(), 0}}));
  EXPECT_FALSE(answer({{0, 0, piece(), 0}}));
  EXPECT_FALSE(answer({{0, 10, piece(), 4087}}));
  EXPECT_FALSE(answer({{data::max_file_size, 1, piece(), 0}}));
}

TEST(ClientMessage, ALengthThatClaimsMoreThanCameIsRefused) {
  // The last four bytes of a caller with no groups are their count, and the file's proof follows.
  Bytes request = encoded(Request{1, 0, 1, Listxattr{{1, 1}, {}}});
  ASSERT_TRUE(decode_request(request));
  request[request.size() - sizeof(Proof) - 2] = 0xff;
  EXPECT_FALSE(decode_request(request));
}

TEST(ClientMessage, AMessageCarriesOneProofForEachInodeItNames) {
  const auto request = [](Operation operation, size_t count) { return decode_request(encode(Request{1, 0, 1, std::move(operation), proofs(count)})); };
  const Rename rename{{1, 1}, "a", {2, 2}, "b", meta::RenameFlag::none, {}};
  EXPECT_FALSE(request(rename, 1));
  EXPECT_FALSE(request(rename, 3));
  const auto two = request(rename, 2);
  ASSERT_TRUE(two);
  EXPECT_EQ(two->proofs, proofs(2));
  EXPECT_TRUE(request(Statfs{}, 0));
  EXPECT_FALSE(request(Statfs{}, 1));

  const auto response = [](Result result, size_t count) {
    return decode_response(encode(Response{1, Fault::none, meta::Error::none, {}, std::move(result), proofs(count)}));
  };
  EXPECT_FALSE(response(attr(), 0));
  EXPECT_FALSE(response(attr(), 2));
  const auto one = response(attr(), 1);
  ASSERT_TRUE(one);
  EXPECT_EQ(one->proofs, proofs(1));
  // An answer that is no success gives no inode, and so no proof.
  const auto refused = decode_response(encode(Response{1, Fault::none, meta::Error::stale, {}, attr(), proofs(1)}));
  ASSERT_TRUE(refused);
  EXPECT_TRUE(refused->proofs.empty());
}

}  // namespace
}  // namespace ath::client
