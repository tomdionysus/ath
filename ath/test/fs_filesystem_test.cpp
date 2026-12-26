//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// libath's filesystem (ath/fs/filesystem.h), from docs/operations.md and decisions 15 and 22:
//
// - A read sees every write answered before it, flushed or not (read-your-writes); holes and the
//   bytes past the committed size read as zeros (D.2, D.3).
// - A flush commits every byte buffered before it: cut into pieces, each stored, staged, laid over
//   the file by the engine's write, and unstaged (D.11, D.12, decision 24).
// - A flush that fails keeps every byte it could not commit, beneath any written since; a file that
//   is gone (stale) takes its bytes with it.
// - The session's bound: a write that would pass it flushes first (decision 15).
// - open takes regular files only (EISDIR, EINVAL), holds the inode until release (K.9), counts
//   against the handle bound (ENFILE), and with O_TRUNC empties the file; a handle is used only for
//   the access it was opened for (EBADF).
// - A size change and a punch land after every write made before them (D.7 to D.9); append writes at
//   the end the file has when it is committed (D.4, M.7b), one flush's appends sharing a group.
// - An append whose answer was lost is asked for again under its name and lands once, and this session
//   never sees appended bytes twice or misses them (decision 71).
// - M.4: a file's bytes are written back unasked once the oldest is dirty_age old; a write-back that
//   fails is tried again after a growing wait, and what it drops is told by the next flush.
// - M.4, the write levels: cut off from the other copies, bytes are committed and a close succeeds; a
//   flush fails until every piece the file has is on a majority of its copies, whoever wrote it, unless
//   the mount's level is one node.
// - Each operation answers by its deadline, on the injected time; every answer is posted to the
//   executor given, never made inline.
// - stop commits what is buffered, ends the session's holds and refuses every later call.
// - Pieces are stored as foreground work and fetched as loader work (decision 15).
// - M.23: a read longer than one plan reads part by part to its end or the file's, each part from
//   one snapshot; read_max bounds it, and a part that fails after others read answers what was read.
// - Locks (P.1 to P.5, M.16, decision 74), against another mount's on one cluster: giving up a write
//   lock commits the file first and fails with it; a close gives up its process's record locks, a
//   release its handle's; fsync records the fence. A lock lost fails every handle that took it, and no
//   other; what was written under it is never committed, every handle being told once, and what was
//   written outside it is kept. While the lease is in doubt nothing is committed.
// - C.11: a piece no node holds and the file still names is refused `io` at once and told of once; the file's
//   other pieces read on, and a write over it mends it. A piece replaced since the plan is read from the new
//   one. A piece out of reach fails that read only.
// - Another founding of the cluster (decision 109): every handle of the last fails until it is released,
//   what was buffered is dropped, and a flush, a read or a wait for a lock under way ends as failed. A file
//   opened since is as any other.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "ath/fs/filesystem.h"
#include "ath/test/fakes/data_fakes.h"
#include "ath/test/fakes/fs_fakes.h"
#include "ath/test/fakes/lock_fakes.h"
#include "ath/test/fakes/meta_fakes.h"

namespace ath::test {
namespace {

using dannan::contract::Fault;
using dannan::contract::Nothing;
using dannan::contract::Outcome;
using fs::Handle;
using fs::OpenFlags;
using meta::Error;
using meta::Reply;
using meta::root_ino;

constexpr dannan::contract::Deadline deadline{std::chrono::seconds(5)};
constexpr meta::SessionId session = 7;
const meta::Caller alice{1000, 100, {}};

data::Bytes pattern(size_t size, uint8_t seed) {
  data::Bytes out(size);
  for (size_t i = 0; i < size; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
  return out;
}

data::Bytes text(const std::string& value) { return data::Bytes(value.begin(), value.end()); }

constexpr OpenFlags read_write{true, true, false, false};

// Keeps the lines logged as errors.
class Errors final : public dannan::status::LogSink {
 public:
  bool enabled(dannan::status::LogLevel) const noexcept override { return true; }
  void write(dannan::status::LogLevel level, std::string_view, std::string_view message) override {
    if (level == dannan::status::LogLevel::error) said.emplace_back(message);
  }
  std::vector<std::string> said;
};

fs::Limits small_limits() {
  fs::Limits limits;
  limits.dirty_bytes = 8192;
  limits.handles = 4;
  limits.io_max = 4096;
  limits.gone = 1;
  return limits;
}

class FilesystemTest : public ::testing::Test {
 protected:
  explicit FilesystemTest(fs::Limits limits = fs::Limits{})
      : metadata(wall, meta::Namespace::Root{0, 0, 0777}),
        cutter(1024),
        strand(boost::asio::make_strand(io)),
        filesystem(fs::Ports{metadata, pieces, hash, cutter, pins, own_locks.locks}, time, tasks.schedule(), strand, session, limits,
                   dannan::status::ScopedLogger(errors, "fs")) {}

  // Calls `call` with a handler, checks it is not answered inline, then runs the io_context until
  // nothing is left to do.
  template <typename T, typename Call>
  Outcome<Reply<T>> await(Call call) {
    std::optional<Outcome<Reply<T>>> out;
    call([&](Outcome<Reply<T>> answer) { out = std::move(answer); });
    EXPECT_FALSE(out.has_value()) << "answered inline";
    io.restart();
    io.run();
    EXPECT_TRUE(out.has_value()) << "never answered";
    return out.value_or(Outcome<Reply<T>>::failure(Fault::failed, "never answered"));
  }

  meta::Ino make(const std::string& name, meta::Type type = meta::Type::regular) {
    meta::NewNode node{type, 0644, 0, type == meta::Type::symlink ? "target" : ""};
    const auto made = await<meta::Attr>([&](auto done) { filesystem.make(root_ino, name, node, alice, deadline, io.get_executor(), done); });
    EXPECT_TRUE(made.ok() && made.value.ok());
    return made.value.value.ino;
  }
  Outcome<Reply<Handle>> open(meta::Ino ino, OpenFlags flags = read_write) {
    return await<Handle>([&](auto done) { filesystem.open(ino, flags, alice, deadline, io.get_executor(), done); });
  }
  Handle opened(meta::Ino ino, OpenFlags flags = read_write) {
    const auto out = open(ino, flags);
    EXPECT_TRUE(out.ok() && out.value.ok()) << meta::error_name(out.value.error) << out.message;
    return out.value.value;
  }
  Outcome<Reply<uint64_t>> write(Handle handle, uint64_t offset, const data::Bytes& bytes) {
    return await<uint64_t>([&](auto done) { filesystem.write(handle, offset, bytes, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<data::Bytes>> read(Handle handle, uint64_t offset, uint64_t length) {
    return await<data::Bytes>([&](auto done) { filesystem.read(handle, offset, length, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<Nothing>> flush(Handle handle) {
    return await<Nothing>([&](auto done) { filesystem.flush(handle, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<Nothing>> release(Handle handle) {
    return await<Nothing>([&](auto done) { filesystem.release(handle, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<meta::Attr>> getattr(meta::Ino ino) {
    return await<meta::Attr>([&](auto done) { filesystem.getattr(ino, deadline, io.get_executor(), done); });
  }
  uint64_t committed_size(meta::Ino ino) { return metadata.space().extents(ino, 0, 0).value.size; }
  // The object the file has at `offset`.
  data::Bytes object_at(meta::Ino ino, uint64_t offset) {
    for (const data::Segment& segment : metadata.space().extents(ino, offset, 1).value.read(offset, 1)) {
      if (!segment.hole()) return segment.piece->object;
    }
    ADD_FAILURE() << "a hole at " << offset;
    return {};
  }
  // A file of `bytes`, committed, and a handle on it.
  std::pair<meta::Ino, Handle> written(const std::string& name, const data::Bytes& bytes) {
    const meta::Ino ino = make(name);
    const Handle handle = opened(ino);
    EXPECT_TRUE(write(handle, 0, bytes).value.ok());
    const auto flushed = flush(handle);
    EXPECT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
    return {ino, handle};
  }

  const std::shared_ptr<Errors> errors = std::make_shared<Errors>();
  boost::asio::io_context io;
  WallFake wall;
  TimeFake time;
  MetadataFake metadata;
  PieceStoreFake pieces;
  HashFake hash;
  CutterFake cutter;
  StagePinsFake pins;
  dannan::contract::Executor strand;
  LockCluster cluster;
  TasksFake tasks{io, time};
  MountLocks own_locks{cluster, tasks, time, strand, 1};
  // Another mount's.
  MountLocks other_locks{cluster, tasks, time, strand, 2};
  fs::Filesystem filesystem;
};

class FilesystemBoundTest : public FilesystemTest {
 protected:
  FilesystemBoundTest() : FilesystemTest(small_limits()) {}
};

fs::Limits noting_reads() {
  fs::Limits limits;
  limits.relatime = true;
  limits.notes = 1;
  return limits;
}

class FilesystemRelatimeTest : public FilesystemTest {
 protected:
  FilesystemRelatimeTest() : FilesystemTest(noting_reads()) {}

  Outcome<Reply<std::string>> readlink(meta::Ino ino) {
    return await<std::string>([&](auto done) { filesystem.readlink(ino, deadline, io.get_executor(), done); });
  }
  void run() {
    io.restart();
    io.run();
  }
  // Reads the link `ino` with the note of that read left waiting for its answer.
  void read_with_its_note_held(meta::Ino ino) {
    std::optional<Outcome<Reply<std::string>>> out;
    metadata.hold_answers(true);
    filesystem.readlink(ino, deadline, io.get_executor(), [&](Outcome<Reply<std::string>> answer) { out = std::move(answer); });
    run();
    ASSERT_EQ(metadata.held(), 1u);
    metadata.release_answers();
    run();
    ASSERT_TRUE(out && out->ok() && out->value.ok()) << "the read waited for its note";
    ASSERT_EQ(metadata.held(), 1u) << "the read was not noted";
    metadata.hold_answers(false);
  }
};

TEST_F(FilesystemTest, NoReadIsNotedUnlessAsked) {  // M.19
  const Handle handle = opened(make("f"));
  ASSERT_TRUE(read(handle, 0, 10).value.ok());
  await<meta::DirPage>([&](auto done) { filesystem.readdir(root_ino, 0, 10, deadline, io.get_executor(), done); });
  EXPECT_TRUE(metadata.reads_noted.empty());
}

TEST_F(FilesystemRelatimeTest, AReadAListingAndAReadlinkAreNoted) {  // T.6
  const meta::Ino file = make("f");
  const meta::Ino link = make("l", meta::Type::symlink);
  const Handle handle = opened(file);
  wall.advance_us(1000);
  ASSERT_TRUE(read(handle, 0, 10).value.ok());
  EXPECT_EQ(metadata.reads_noted, std::vector<meta::Ino>{file});
  EXPECT_EQ(getattr(file).value.value.atime, static_cast<int64_t>(wall.unix_us()) * 1000);
  ASSERT_TRUE(await<meta::DirPage>([&](auto done) { filesystem.readdir(root_ino, 0, 10, deadline, io.get_executor(), done); }).value.ok());
  EXPECT_EQ(metadata.reads_noted, (std::vector<meta::Ino>{file, root_ino}));
  ASSERT_TRUE(readlink(link).value.ok());
  EXPECT_EQ(metadata.reads_noted, (std::vector<meta::Ino>{file, root_ino, link}));
}

TEST_F(FilesystemRelatimeTest, AReadThatReadNothingOrAskedNotToBeIsNotNoted) {  // T.6
  const meta::Ino file = make("f");
  const Handle quiet = opened(file, OpenFlags{true, false, false, false, true});
  const Handle handle = opened(file);
  ASSERT_TRUE(read(quiet, 0, 10).value.ok());
  ASSERT_TRUE(read(handle, 0, 0).value.ok());
  EXPECT_FALSE(readlink(file).value.ok());
  EXPECT_FALSE(await<meta::DirPage>([&](auto done) { filesystem.readdir(file, 0, 10, deadline, io.get_executor(), done); }).value.ok());
  EXPECT_TRUE(metadata.reads_noted.empty());
  ASSERT_TRUE(read(handle, 0, 10).value.ok());
  EXPECT_EQ(metadata.reads_noted, std::vector<meta::Ino>{file});
}

TEST_F(FilesystemRelatimeTest, AReadDoesNotWaitForItsNoteAndAnInodeHasOneAtATime) {  // M.19
  const meta::Ino link = make("l", meta::Type::symlink);
  ASSERT_NO_FATAL_FAILURE(read_with_its_note_held(link));
  ASSERT_TRUE(readlink(link).value.ok());
  EXPECT_EQ(metadata.reads_noted.size(), 1u);
  metadata.release_answers();
  run();
  ASSERT_TRUE(readlink(link).value.ok());
  EXPECT_EQ(metadata.reads_noted.size(), 2u);
}

TEST_F(FilesystemRelatimeTest, AReadPastTheBoundIsAnsweredAndNotNoted) {  // M.19
  const meta::Ino link = make("l", meta::Type::symlink);
  const meta::Ino other = make("m", meta::Type::symlink);
  ASSERT_NO_FATAL_FAILURE(read_with_its_note_held(link));
  ASSERT_TRUE(readlink(other).value.ok());
  EXPECT_EQ(metadata.reads_noted, std::vector<meta::Ino>{link});
  metadata.release_answers();
  run();
  ASSERT_TRUE(readlink(other).value.ok());
  EXPECT_EQ(metadata.reads_noted, (std::vector<meta::Ino>{link, other}));
}

TEST_F(FilesystemRelatimeTest, ANoteThatFailsHarmsNothing) {  // M.19
  const meta::Ino link = make("l", meta::Type::symlink);
  std::optional<Outcome<Reply<std::string>>> out;
  metadata.hold_answers(true);
  filesystem.readlink(link, deadline, io.get_executor(), [&](Outcome<Reply<std::string>> answer) { out = std::move(answer); });
  run();
  metadata.hold_answers(false);
  metadata.fail_next(Fault::unavailable);
  metadata.release_answers();
  run();
  ASSERT_TRUE(out && out->ok() && out->value.ok());
  EXPECT_EQ(metadata.reads_noted.size(), 1u);
  ASSERT_TRUE(readlink(link).value.ok());
  EXPECT_EQ(metadata.reads_noted.size(), 2u);
}

TEST_F(FilesystemTest, AReadSeesAWriteNotYetFlushed) {  // read-your-writes
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const auto wrote = write(handle, 0, text("hello"));
  ASSERT_TRUE(wrote.ok() && wrote.value.ok());
  EXPECT_EQ(wrote.value.value, 5u);
  EXPECT_EQ(pieces.puts, 0);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("hello"));
  const auto attr = getattr(ino);
  ASSERT_TRUE(attr.ok() && attr.value.ok());
  EXPECT_EQ(attr.value.value.size, 5u);
  EXPECT_EQ(committed_size(ino), 0u);
}

TEST_F(FilesystemTest, AFlushCommitsEveryBufferedByte) {  // D.11, decision 24
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(3000, 1);
  ASSERT_TRUE(write(handle, 0, bytes).ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_EQ(committed_size(ino), 3000u);
  // Cut into 1024-byte pieces: three, each staged and then unstaged once committed.
  EXPECT_EQ(pieces.puts, 3);
  EXPECT_EQ(pins.stages, 3);
  EXPECT_EQ(pins.unstages, 3);
  EXPECT_EQ(pins.count(session), 0u);
  EXPECT_EQ(pieces.last_work, dannan::sched::WorkClass::foreground);
  const auto got = read(handle, 0, 4096);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, bytes);
  EXPECT_EQ(pieces.last_work, dannan::sched::WorkClass::loader);
}

TEST_F(FilesystemTest, AReadOfAPieceNoNodeHoldsIsRefusedAndToldOnce) {  // C.11
  const auto [ino, handle] = written("f", pattern(2048, 1));
  pieces.lose(object_at(ino, 1024));
  for (int i = 0; i < 2; ++i) {
    const auto got = read(handle, 0, 2048);
    ASSERT_TRUE(got.ok()) << got.message;
    EXPECT_EQ(got.value.error, Error::io);
  }
  ASSERT_EQ(errors->said.size(), 1u);
  EXPECT_NE(errors->said[0].find("inode " + std::to_string(ino) + " "), std::string::npos) << errors->said[0];
  EXPECT_NE(errors->said[0].find("offset 1024"), std::string::npos) << errors->said[0];
}

TEST_F(FilesystemTest, TheRestOfAFileWithAGonePieceReadsAndAWriteOverItMendsIt) {  // C.11
  const data::Bytes bytes = pattern(2048, 1);
  const auto [ino, handle] = written("f", bytes);
  pieces.lose(object_at(ino, 1024));
  EXPECT_EQ(read(handle, 1024, 1024).value.error, Error::io);
  const auto rest = read(handle, 0, 1024);
  ASSERT_TRUE(rest.ok() && rest.value.ok()) << rest.message;
  EXPECT_EQ(rest.value.value, data::Bytes(bytes.begin(), bytes.begin() + 1024));
  const data::Bytes over = pattern(1024, 9);
  ASSERT_TRUE(write(handle, 1024, over).value.ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
  const auto mended = read(handle, 1024, 1024);
  ASSERT_TRUE(mended.ok() && mended.value.ok()) << mended.message;
  EXPECT_EQ(mended.value.value, over);
}

TEST_F(FilesystemTest, AReadWhosePieceWasReplacedReadsTheNewOne) {  // C.11: replaced and collected is not gone
  const auto [ino, handle] = written("f", pattern(1024, 1));
  const data::Bytes over = pattern(1024, 9);
  pieces.lose(object_at(ino, 0));
  pieces.hold(true);
  std::optional<Outcome<Reply<data::Bytes>>> got;
  filesystem.read(handle, 0, 1024, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> answer) { got = std::move(answer); });
  io.restart();
  io.run();
  ASSERT_EQ(pieces.held(), 1u);
  pieces.hold(false);
  ASSERT_TRUE(write(handle, 0, over).value.ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
  EXPECT_FALSE(got.has_value());
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(got && got->ok() && got->value.ok());
  EXPECT_EQ(got->value.value, over);
  EXPECT_TRUE(errors->said.empty());
}

TEST_F(FilesystemTest, AReadOutOfReachFailsAndTheNextAsksAgain) {  // C.11
  const data::Bytes bytes = pattern(1024, 1);
  const auto [ino, handle] = written("f", bytes);
  pieces.fail_next(Fault::unavailable);
  EXPECT_EQ(read(handle, 0, 1024).fault, Fault::unavailable);
  EXPECT_TRUE(errors->said.empty());
  const auto got = read(handle, 0, 1024);
  ASSERT_TRUE(got.ok() && got.value.ok()) << got.message;
  EXPECT_EQ(got.value.value, bytes);
}

TEST_F(FilesystemBoundTest, TheGonePiecesToldOfAreBounded) {  // C.11, Limits::gone
  const auto [first, a] = written("a", pattern(1024, 1));
  const auto [second, b] = written("b", pattern(1024, 2));
  pieces.lose(object_at(first, 0));
  pieces.lose(object_at(second, 0));
  for (const Handle handle : {a, b, b, a}) EXPECT_EQ(read(handle, 0, 1024).value.error, Error::io);
  EXPECT_EQ(errors->said.size(), 3u);
}

TEST_F(FilesystemTest, AFailedFlushKeepsTheBytes) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("keep me")).ok());
  pieces.fail_next(Fault::unavailable);
  const auto flushed = flush(handle);
  EXPECT_EQ(flushed.fault, Fault::unavailable);
  EXPECT_EQ(filesystem.dirty_bytes(), 7u);
  EXPECT_EQ(committed_size(ino), 0u);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("keep me"));
  const auto again = flush(handle);
  ASSERT_TRUE(again.ok() && again.value.ok());
  EXPECT_EQ(committed_size(ino), 7u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, AWriteDuringAFailedFlushStaysOverTheRestoredBytes) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("oooooo")).ok());
  pieces.hold(true);
  std::optional<Outcome<Reply<Nothing>>> flushed;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  io.restart();
  io.run();
  ASSERT_EQ(pieces.held(), 1u);
  // Newer bytes, written while the flush holds the old ones; then the commit fails.
  ASSERT_TRUE(write(handle, 2, text("NN")).ok());
  metadata.fail_next(Fault::unavailable);
  pieces.hold(false);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(flushed.has_value());
  EXPECT_EQ(flushed->fault, Fault::unavailable);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("ooNNoo"));
  EXPECT_EQ(filesystem.dirty_bytes(), 6u);
}

TEST_F(FilesystemTest, AReadDuringAFlushSeesItsBytes) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  pieces.hold(true);
  std::optional<Outcome<Reply<Nothing>>> flushed;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  io.restart();
  io.run();
  ASSERT_TRUE(write(handle, 3, text("de")).ok());
  pieces.hold(false);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("abcde"));
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(flushed && flushed->ok() && flushed->value.ok());
  // The bytes written after the flush began wait for the next one.
  EXPECT_EQ(committed_size(ino), 3u);
  EXPECT_EQ(filesystem.dirty_bytes(), 2u);
}

TEST_F(FilesystemTest, AFlushAskedDuringAnotherCoversTheNewerWrites) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  pieces.hold(true);
  std::vector<Outcome<Reply<Nothing>>> answers;
  const auto keep = [&](Outcome<Reply<Nothing>> out) { answers.push_back(std::move(out)); };
  filesystem.flush(handle, deadline, io.get_executor(), keep);
  io.restart();
  io.run();
  ASSERT_TRUE(write(handle, 3, text("de")).ok());
  filesystem.flush(handle, deadline, io.get_executor(), keep);
  io.restart();
  io.run();
  pieces.hold(false);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_EQ(answers.size(), 2u);
  EXPECT_TRUE(answers[0].ok() && answers[0].value.ok());
  EXPECT_TRUE(answers[1].ok() && answers[1].value.ok());
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, HolesAndTheTailReadAsZeros) {  // D.2, D.3
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 2048, text("zz")).ok());
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_TRUE(write(handle, 4000, text("y")).ok());
  const auto got = read(handle, 0, 8192);
  ASSERT_TRUE(got.ok() && got.value.ok());
  ASSERT_EQ(got.value.value.size(), 4001u);
  data::Bytes expected(4001, 0);
  expected[2048] = 'z';
  expected[2049] = 'z';
  expected[4000] = 'y';
  EXPECT_EQ(got.value.value, expected);
  const auto past = read(handle, 5000, 10);
  ASSERT_TRUE(past.ok() && past.value.ok());
  EXPECT_TRUE(past.value.value.empty());
}

// M.23: a read past one plan is not cut to it; it reads to the end of the file.
TEST_F(FilesystemTest, AReadPastIoMaxReadsToTheEndOfTheFile) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes head = pattern(fs::Limits{}.io_max, 3);
  const data::Bytes tail = pattern(100, 4);
  ASSERT_TRUE(write(handle, 0, head).ok());
  ASSERT_TRUE(write(handle, fs::Limits{}.io_max, tail).ok());
  const auto got = read(handle, 0, fs::Limits{}.io_max * 2);
  ASSERT_TRUE(got.ok() && got.value.ok());
  data::Bytes want = head;
  want.insert(want.end(), tail.begin(), tail.end());
  EXPECT_EQ(got.value.value, want);
}

fs::Limits wide_limits() {
  fs::Limits limits;
  limits.io_max = 4 * meta::extents_range_max;
  return limits;
}

class FilesystemWideTest : public FilesystemTest {
 protected:
  FilesystemWideTest() : FilesystemTest(wide_limits()) {}
};

// A part's plan is one extents answer, so with an io_max past it a read takes as many answers as
// its range needs, and reads it all (M.23).
TEST_F(FilesystemWideTest, AReadPastTheLongestExtentsAnswerReadsEveryPart) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(2 * meta::extents_range_max, 5);
  ASSERT_TRUE(write(handle, 0, bytes).ok());
  ASSERT_TRUE(flush(handle).ok());
  const auto got = read(handle, 100, 2 * meta::extents_range_max);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, data::Bytes(bytes.begin() + 100, bytes.end()));
}

// A file ending on a part's boundary: the next part reads nothing, and the read answers the file.
TEST_F(FilesystemBoundTest, AReadOfAFileEndingOnAPartBoundaryAnswersTheFile) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(8192, 6);
  ASSERT_TRUE(write(handle, 0, data::Bytes(bytes.begin(), bytes.begin() + 4096)).ok());
  ASSERT_TRUE(write(handle, 4096, data::Bytes(bytes.begin() + 4096, bytes.end())).ok());
  ASSERT_TRUE(flush(handle).ok());
  const auto got = read(handle, 0, 40960);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, bytes);
}

fs::Limits read_bound_limits() {
  fs::Limits limits = small_limits();
  limits.read_max = 6000;
  return limits;
}

class FilesystemReadBoundTest : public FilesystemTest {
 protected:
  FilesystemReadBoundTest() : FilesystemTest(read_bound_limits()) {}
};

// read_max bounds one read, across its parts (Linux's MAX_RW_COUNT by default).
TEST_F(FilesystemReadBoundTest, AReadIsBoundedByReadMax) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(8192, 7);
  ASSERT_TRUE(write(handle, 0, data::Bytes(bytes.begin(), bytes.begin() + 4096)).ok());
  ASSERT_TRUE(write(handle, 4096, data::Bytes(bytes.begin() + 4096, bytes.end())).ok());
  ASSERT_TRUE(flush(handle).ok());
  const auto got = read(handle, 0, 8192);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, data::Bytes(bytes.begin(), bytes.begin() + 6000));
}

// A part that fails after the first read answers the first part's bytes, as read(2) answers a short
// count: the first part's fetches are held, and the second part's first fetch is failed.
TEST_F(FilesystemBoundTest, APartFailingAfterOneReadAnswersWhatWasRead) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(8192, 8);
  ASSERT_TRUE(write(handle, 0, data::Bytes(bytes.begin(), bytes.begin() + 4096)).ok());
  ASSERT_TRUE(write(handle, 4096, data::Bytes(bytes.begin() + 4096, bytes.end())).ok());
  ASSERT_TRUE(flush(handle).ok());
  std::optional<Outcome<Reply<data::Bytes>>> out;
  pieces.hold(true);
  filesystem.read(handle, 0, 8192, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> answer) { out = std::move(answer); });
  io.restart();
  io.run();
  ASSERT_FALSE(out.has_value());
  ASSERT_GT(pieces.held(), 0u);
  pieces.hold(false);
  pieces.fail_next(Fault::failed);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(out.has_value());
  ASSERT_TRUE(out->ok() && out->value.ok()) << out->message;
  EXPECT_EQ(out->value.value, data::Bytes(bytes.begin(), bytes.begin() + 4096));
}

// The store of a client is told which file has the bytes, and where: the start of a read inside an
// extent, and past a hole.
TEST_F(FilesystemTest, AReadNamesTheFileAndThePlaceOfWhatItAsksFor) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abcdef")).ok());
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_TRUE(write(handle, 100, text("ghij")).ok());
  ASSERT_TRUE(flush(handle).ok());
  const uint64_t generation = getattr(ino).value.value.generation;
  pieces.places.clear();
  const auto got = read(handle, 2, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(pieces.places, (std::vector<data::FilePlace>{{ino, generation, 2}, {ino, generation, 100}}));
}

// The bytes a read planned for were replaced before the store looked at the file: the read answers the
// file as it is now.
TEST_F(FilesystemTest, AReadOfBytesReplacedSinceIsPlannedAgain) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("old")).ok());
  ASSERT_TRUE(flush(handle).ok());
  std::optional<Outcome<Reply<data::Bytes>>> out;
  pieces.fail_next(Fault::conflict);
  pieces.hold(true);
  filesystem.read(handle, 0, 100, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> answer) { out = std::move(answer); });
  io.restart();
  io.run();
  ASSERT_EQ(pieces.held(), 1u);
  pieces.hold(false);
  ASSERT_TRUE(write(handle, 0, text("newer")).ok());
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_FALSE(out.has_value());
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(out.has_value());
  ASSERT_TRUE(out->ok() && out->value.ok()) << out->message;
  EXPECT_EQ(out->value.value, text("newer"));
}

// So is a later part: the read is not cut short at what came before it.
TEST_F(FilesystemBoundTest, ALaterPartReplacedSinceIsPlannedAgain) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const data::Bytes bytes = pattern(8192, 9);
  ASSERT_TRUE(write(handle, 0, data::Bytes(bytes.begin(), bytes.begin() + 4096)).ok());
  ASSERT_TRUE(write(handle, 4096, data::Bytes(bytes.begin() + 4096, bytes.end())).ok());
  ASSERT_TRUE(flush(handle).ok());
  std::optional<Outcome<Reply<data::Bytes>>> out;
  pieces.hold(true);
  filesystem.read(handle, 0, 8192, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> answer) { out = std::move(answer); });
  io.restart();
  io.run();
  ASSERT_FALSE(out.has_value());
  ASSERT_GT(pieces.held(), 0u);
  pieces.hold(false);
  pieces.fail_next(Fault::conflict);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(out.has_value());
  ASSERT_TRUE(out->ok() && out->value.ok()) << out->message;
  EXPECT_EQ(out->value.value, bytes);
}

// The plan is made again only within the read's deadline.
TEST_F(FilesystemTest, AReadIsNotPlannedAgainPastItsDeadline) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("old")).ok());
  ASSERT_TRUE(flush(handle).ok());
  std::optional<Outcome<Reply<data::Bytes>>> out;
  pieces.fail_next(Fault::conflict);
  pieces.hold(true);
  filesystem.read(handle, 0, 100, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> answer) { out = std::move(answer); });
  io.restart();
  io.run();
  ASSERT_EQ(pieces.held(), 1u);
  const int asked = pieces.gets;
  time.advance(deadline);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(out->fault, Fault::timed_out);
  EXPECT_EQ(pieces.gets, asked);
}

TEST_F(FilesystemBoundTest, AWritePastTheBoundFlushesFirst) {  // decision 15
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, pattern(4096, 1)).ok());
  ASSERT_TRUE(write(handle, 4096, pattern(4096, 2)).ok());
  EXPECT_EQ(pieces.puts, 0);
  EXPECT_EQ(filesystem.dirty_bytes(), 8192u);
  const auto third = write(handle, 8192, pattern(4096, 3));
  ASSERT_TRUE(third.ok() && third.value.ok());
  EXPECT_GT(pieces.puts, 0);
  EXPECT_EQ(committed_size(ino), 8192u);
  EXPECT_EQ(filesystem.dirty_bytes(), 4096u);
}

TEST_F(FilesystemBoundTest, AWriteLargerThanIoMaxIsRefused) {
  const Handle handle = opened(make("f"));
  const auto wrote = write(handle, 0, pattern(4097, 1));
  ASSERT_TRUE(wrote.ok());
  EXPECT_EQ(wrote.value.error, Error::invalid);
}

TEST_F(FilesystemBoundTest, OpenPastTheHandleBoundIsRefused) {  // ENFILE
  const meta::Ino ino = make("f");
  for (int i = 0; i < 4; ++i) opened(ino);
  const auto fifth = open(ino);
  ASSERT_TRUE(fifth.ok());
  EXPECT_EQ(fifth.value.error, Error::too_many_files);
}

TEST_F(FilesystemTest, OpenTakesRegularFilesOnly) {
  const auto dir = open(root_ino);
  ASSERT_TRUE(dir.ok());
  EXPECT_EQ(dir.value.error, Error::is_directory);
  const auto link = open(make("l", meta::Type::symlink));
  ASSERT_TRUE(link.ok());
  EXPECT_EQ(link.value.error, Error::invalid);
  const auto none = open(9999);
  ASSERT_TRUE(none.ok());
  EXPECT_EQ(none.value.error, Error::stale);
}

TEST_F(FilesystemTest, AHandleIsUsedOnlyForItsAccess) {  // EBADF
  const meta::Ino ino = make("f");
  const Handle reader = opened(ino, OpenFlags{true, false, false, false});
  const auto wrote = write(reader, 0, text("x"));
  ASSERT_TRUE(wrote.ok());
  EXPECT_EQ(wrote.value.error, Error::bad_handle);
  const Handle writer = opened(ino, OpenFlags{false, true, false, false});
  const auto got = read(writer, 0, 1);
  ASSERT_TRUE(got.ok());
  EXPECT_EQ(got.value.error, Error::bad_handle);
  const auto unknown = read(12345, 0, 1);
  ASSERT_TRUE(unknown.ok());
  EXPECT_EQ(unknown.value.error, Error::bad_handle);
  ASSERT_TRUE(release(reader).ok());
  const auto after = read(reader, 0, 1);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.error, Error::bad_handle);
}

TEST_F(FilesystemTest, OpenWithTruncateEmptiesTheFile) {  // O_TRUNC
  const meta::Ino ino = make("f");
  const Handle first = opened(ino);
  ASSERT_TRUE(write(first, 0, text("old bytes")).ok());
  ASSERT_TRUE(flush(first).ok());
  ASSERT_TRUE(write(first, 20, text("buffered")).ok());
  const Handle second = opened(ino, OpenFlags{true, true, false, true});
  const auto attr = getattr(ino);
  ASSERT_TRUE(attr.ok() && attr.value.ok());
  EXPECT_EQ(attr.value.value.size, 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  const auto got = read(second, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_TRUE(got.value.value.empty());
}

TEST_F(FilesystemTest, ASizeChangeLandsAfterEarlierWrites) {  // D.7, D.8
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("0123456789")).ok());
  meta::SetAttr set;
  set.size = 4;
  const auto cut = await<meta::Attr>([&](auto done) { filesystem.setattr(ino, set, alice, deadline, io.get_executor(), done); });
  ASSERT_TRUE(cut.ok() && cut.value.ok());
  EXPECT_EQ(cut.value.value.size, 4u);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("0123"));
  // Growing leaves a hole.
  set.size = 6;
  ASSERT_TRUE(await<meta::Attr>([&](auto done) { filesystem.setattr(ino, set, alice, deadline, io.get_executor(), done); }).ok());
  const auto grown = read(handle, 0, 100);
  ASSERT_TRUE(grown.ok() && grown.value.ok());
  EXPECT_EQ(grown.value.value, (data::Bytes{'0', '1', '2', '3', 0, 0}));
}

TEST_F(FilesystemTest, APunchLandsAfterEarlierWrites) {  // D.9
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abcdefgh")).ok());
  const auto punched = await<meta::Attr>([&](auto done) { filesystem.punch(ino, 2, 3, alice, deadline, io.get_executor(), done); });
  ASSERT_TRUE(punched.ok() && punched.value.ok());
  EXPECT_EQ(punched.value.value.size, 8u);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, (data::Bytes{'a', 'b', 0, 0, 0, 'f', 'g', 'h'}));
}

class FilesystemSeekTest : public FilesystemTest {
 protected:
  Outcome<Reply<uint64_t>> seek(Handle handle, uint64_t offset, meta::Seek what) {
    return await<uint64_t>([&](auto done) { filesystem.seek(handle, offset, what, deadline, io.get_executor(), done); });
  }
};

TEST_F(FilesystemSeekTest, ASeekCountsWhatIsBuffered) {  // D.10
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 100, text("abc")).ok());
  ASSERT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(seek(handle, 0, meta::Seek::data).value.value, 100u);
  EXPECT_EQ(committed_size(ino), 103u);
  EXPECT_EQ(seek(handle, 101, meta::Seek::hole).value.value, 103u);
  EXPECT_EQ(seek(handle, 103, meta::Seek::data).value.error, Error::no_address);
}

TEST_F(FilesystemSeekTest, ASearchGoesOnFromWhereEachStepReached) {  // D.10
  const Handle handle = opened(make("f"));
  ASSERT_TRUE(write(handle, 25, text("abc")).ok());
  metadata.seek_step = 10;
  EXPECT_EQ(seek(handle, 0, meta::Seek::data).value.value, 25u);
  EXPECT_EQ(metadata.seeks, (std::vector<uint64_t>{0, 10, 20}));
}

TEST_F(FilesystemSeekTest, AFileCutUnderASearchForAHoleIsSearchedAgain) {  // D.10
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, pattern(30, 1)).ok());
  ASSERT_TRUE(flush(handle).ok());
  metadata.seek_step = 10;
  metadata.hold_answers(true);
  std::optional<Outcome<Reply<uint64_t>>> out;
  filesystem.seek(handle, 2, meta::Seek::hole, deadline, io.get_executor(), [&](Outcome<Reply<uint64_t>> answer) { out = std::move(answer); });
  io.restart();
  io.run();
  // The first step has looked to 12; another node cuts the file to 5.
  ASSERT_EQ(metadata.seeks, (std::vector<uint64_t>{2}));
  ASSERT_EQ(metadata.held(), 1u);
  metadata.hold_answers(false);
  meta::SetAttr cut;
  cut.size = 5;
  metadata.setattr(ino, cut, alice, deadline, io.get_executor(), [](Outcome<Reply<meta::Attr>> answer) { EXPECT_TRUE(answer.ok() && answer.value.ok()); });
  ASSERT_EQ(committed_size(ino), 5u);
  metadata.release_answers();
  io.restart();
  io.run();
  ASSERT_TRUE(out && out->ok() && out->value.ok());
  EXPECT_EQ(out->value.value, 5u);
  EXPECT_EQ(metadata.seeks, (std::vector<uint64_t>{2, 12, 2}));
}

TEST_F(FilesystemSeekTest, ASeekNeedsAnOpenFileAndAnswersItsFlushsFailure) {  // D.10
  const Handle handle = opened(make("f"));
  EXPECT_EQ(seek(handle + 1, 0, meta::Seek::data).value.error, Error::bad_handle);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  metadata.fail_next(Fault::unavailable, 1);
  EXPECT_FALSE(seek(handle, 0, meta::Seek::data).ok());
  EXPECT_TRUE(metadata.seeks.empty());
}

TEST_F(FilesystemTest, AppendWritesAtTheEnd) {  // D.4
  const meta::Ino ino = make("f");
  const Handle plain = opened(ino);
  ASSERT_TRUE(write(plain, 0, text("abc")).ok());
  ASSERT_TRUE(flush(plain).ok());
  ASSERT_TRUE(write(plain, 3, text("de")).ok());
  const Handle appender = opened(ino, OpenFlags{true, true, true, false});
  ASSERT_TRUE(write(appender, 0, text("XY")).ok());
  const auto got = read(plain, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("abcdeXY"));
}

TEST_F(FilesystemTest, AnAppendBufferedWhileAnotherIsCommittedOverwritesNothing) {  // M.7b
  const meta::Ino ino = make("f");
  const Handle mine = opened(ino, OpenFlags{true, true, true, false});
  ASSERT_TRUE(write(mine, 0, text("mine")).ok());
  // Another session's append reaches the file first, as a merge brings another node's.
  fs::Filesystem other(fs::Ports{metadata, pieces, hash, cutter, pins, other_locks.locks}, time, tasks.schedule(), strand, session + 1, fs::Limits{},
                       dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs"));
  const auto theirs = await<Handle>([&](auto done) { other.open(ino, OpenFlags{true, true, true, false}, alice, deadline, io.get_executor(), done); });
  ASSERT_TRUE(theirs.ok() && theirs.value.ok());
  ASSERT_TRUE(await<uint64_t>([&](auto done) { other.write(theirs.value.value, 0, text("theirs"), deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(await<Nothing>([&](auto done) { other.flush(theirs.value.value, deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(flush(mine).ok());
  EXPECT_EQ(committed_size(ino), 10u);
  const auto got = read(mine, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("theirsmine"));
}

constexpr OpenFlags appending{true, true, true, false};

TEST_F(FilesystemTest, OneFlushsAppendsShareAGroup) {  // M.7b
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  const data::Bytes first = pattern(3000, 1);
  const data::Bytes second = pattern(100, 9);
  ASSERT_TRUE(write(handle, 0, first).ok());
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_TRUE(write(handle, 0, second).ok());
  ASSERT_TRUE(flush(handle).ok());
  // Three pieces, then one of a later flush: the first of each flush begins a group.
  ASSERT_EQ(metadata.appends.size(), 4u);
  EXPECT_TRUE(metadata.appends[0].group.empty());
  EXPECT_FALSE(metadata.appends[1].group.empty());
  EXPECT_EQ(metadata.appends[2].group, metadata.appends[1].group);
  EXPECT_TRUE(metadata.appends[3].group.empty());
  for (size_t i = 1; i < metadata.appends.size(); ++i) EXPECT_GT(metadata.appends[i].id.sequence, metadata.appends[i - 1].id.sequence);
  EXPECT_EQ(metadata.appends[0].id.session, session);
  EXPECT_EQ(pins.count(session), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  data::Bytes whole = first;
  whole.insert(whole.end(), second.begin(), second.end());
  const auto got = read(handle, 0, 4096);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, whole);
}

TEST_F(FilesystemTest, AnAppendWhoseAnswerWasLostIsAskedAgainAndLandsOnce) {  // decision 71
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("once")).ok());
  metadata.lose_next();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
  // Bytes appended since are another piece: the one in doubt keeps its bytes and its name.
  ASSERT_TRUE(write(handle, 0, text("more")).ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
  ASSERT_EQ(metadata.appends.size(), 3u);
  EXPECT_EQ(metadata.appends[1].id.sequence, metadata.appends[0].id.sequence);
  EXPECT_EQ(metadata.appends[1].length, 4u);
  EXPECT_NE(metadata.appends[2].id.sequence, metadata.appends[1].id.sequence);
  EXPECT_EQ(committed_size(ino), 8u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, AnAppendRefusedForGoodIsDroppedAndEachDescriptorToldOnce) {  // M.36, decision 91
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  const Handle other = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("lost")).ok());
  metadata.lose_next();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  metadata.refuse_bytes(Error::io);
  const auto refused = flush(handle);
  ASSERT_TRUE(refused.ok()) << refused.message;
  EXPECT_EQ(refused.value.error, Error::io);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  // The one that asked was told by its own answer; the other is told at its next flush, and once.
  const auto again = flush(handle);
  EXPECT_TRUE(again.ok() && again.value.ok()) << again.message;
  EXPECT_FALSE(flush(other).ok());
  const auto told = flush(other);
  EXPECT_TRUE(told.ok() && told.value.ok()) << told.message;
  // It is not asked for again, and what is appended next is another piece.
  EXPECT_EQ(metadata.appends.size(), 2u);
  ASSERT_TRUE(write(handle, 0, text("next")).ok());
  const auto next = flush(handle);
  ASSERT_TRUE(next.ok() && next.value.ok()) << next.message;
  ASSERT_EQ(metadata.appends.size(), 3u);
  EXPECT_NE(metadata.appends[2].id.sequence, metadata.appends[1].id.sequence);
}

TEST_F(FilesystemTest, TheRestOfAFlushsAppendsGoWithTheOneRefusedForGood) {  // M.36, decision 91
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, pattern(3000, 1)).ok());
  metadata.lose_next();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  // Of another flush, so it is another group.
  ASSERT_TRUE(write(handle, 0, text("next")).ok());
  metadata.refuse_bytes(Error::io);
  EXPECT_EQ(flush(handle).value.error, Error::io);
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
  const auto next = flush(handle);
  ASSERT_TRUE(next.ok() && next.value.ok()) << next.message;
  ASSERT_EQ(metadata.appends.size(), 3u);
  EXPECT_EQ(metadata.appends[2].length, 4u);
  EXPECT_TRUE(metadata.appends[2].group.empty());
}

TEST_F(FilesystemTest, AWriteRefusedForGoodIsNotMadeLater) {  // M.36, decision 91
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const Handle other = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("lost")).ok());
  ASSERT_TRUE(write(handle, 100, text("kept")).ok());
  metadata.refuse_bytes(Error::io);
  const auto refused = flush(handle);
  ASSERT_TRUE(refused.ok()) << refused.message;
  EXPECT_EQ(refused.value.error, Error::io);
  // Only the bytes refused go: a later flush makes the others.
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
  EXPECT_FALSE(flush(other).ok());
  const auto again = flush(handle);
  ASSERT_TRUE(again.ok() && again.value.ok()) << again.message;
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_EQ(metadata.writes_first_sent.size(), 2u);
  const auto got = read(handle, 0, 4);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, data::Bytes(4, 0));
}

TEST_F(FilesystemTest, AReadSettlesAnAppendInDoubtFirst) {  // read-your-writes, decision 71
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("once")).ok());
  metadata.lose_next();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("once"));
  EXPECT_EQ(committed_size(ino), 4u);
}

TEST_F(FilesystemTest, ALookThatCannotSettleAnAppendFails) {  // decision 71
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("once")).ok());
  metadata.lose_next();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  pieces.fail_next(Fault::unavailable);
  EXPECT_EQ(getattr(ino).fault, Fault::unavailable);
  const auto attr = getattr(ino);
  ASSERT_TRUE(attr.ok() && attr.value.ok());
  EXPECT_EQ(attr.value.value.size, 4u);
}

TEST_F(FilesystemTest, ALookDuringAnAppendsCommitWaitsForIt) {  // read-your-writes, decision 71
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  metadata.hold_answers(true);
  std::optional<Outcome<Reply<Nothing>>> flushed;
  std::optional<Outcome<Reply<data::Bytes>>> got;
  std::optional<Outcome<Reply<meta::Attr>>> attr;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  io.restart();
  io.run();
  ASSERT_EQ(metadata.held(), 1u);
  // The append has landed and this session does not know it. More is appended behind it.
  ASSERT_TRUE(write(handle, 0, text("de")).ok());
  filesystem.read(handle, 0, 100, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> out) { got = std::move(out); });
  filesystem.getattr(ino, deadline, io.get_executor(), [&](Outcome<Reply<meta::Attr>> out) { attr = std::move(out); });
  io.restart();
  io.run();
  EXPECT_EQ(metadata.held(), 1u);
  metadata.hold_answers(false);
  metadata.release_answers();
  io.restart();
  io.run();
  ASSERT_TRUE(flushed && flushed->ok() && flushed->value.ok());
  ASSERT_TRUE(got && got->ok() && got->value.ok());
  EXPECT_EQ(got->value.value, text("abcde"));
  ASSERT_TRUE(attr && attr->ok() && attr->value.ok());
  EXPECT_EQ(attr->value.value.size, 5u);
}

TEST_F(FilesystemTest, ALookOvertakenByAnAppendLooksAgain) {  // read-your-writes, decision 71
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  std::optional<Outcome<Reply<data::Bytes>>> got;
  std::optional<Outcome<Reply<meta::Attr>>> attr;
  // Both look at the file before the append is committed, and hear of it after.
  metadata.hold_answers(true);
  filesystem.read(handle, 0, 100, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> out) { got = std::move(out); });
  filesystem.getattr(ino, deadline, io.get_executor(), [&](Outcome<Reply<meta::Attr>> out) { attr = std::move(out); });
  io.restart();
  io.run();
  ASSERT_EQ(metadata.held(), 2u);
  metadata.hold_answers(false);
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_EQ(committed_size(ino), 3u);
  metadata.release_answers();
  io.restart();
  io.run();
  ASSERT_TRUE(got && got->ok() && got->value.ok());
  EXPECT_EQ(got->value.value, text("abc"));
  ASSERT_TRUE(attr && attr->ok() && attr->value.ok());
  EXPECT_EQ(attr->value.value.size, 3u);
}

TEST_F(FilesystemTest, AReadLeavesOutWhatWasAppendedAfterItAsked) {
  const meta::Ino ino = make("f");
  const Handle appender = opened(ino, appending);
  const Handle plain = opened(ino);
  std::optional<Outcome<Reply<data::Bytes>>> got;
  metadata.hold_answers(true);
  filesystem.read(plain, 0, 100, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> out) { got = std::move(out); });
  io.restart();
  io.run();
  ASSERT_EQ(metadata.held(), 1u);
  // The append follows the range, which the read has not seen.
  ASSERT_TRUE(write(plain, 0, text("abc")).ok());
  ASSERT_TRUE(write(appender, 0, text("de")).ok());
  metadata.hold_answers(false);
  metadata.release_answers();
  io.restart();
  io.run();
  ASSERT_TRUE(got && got->ok() && got->value.ok());
  EXPECT_TRUE(got->value.value.empty());
}

TEST_F(FilesystemTest, GetattrCountsARangeCommittedWhileItLooks) {  // read-your-writes
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  std::optional<Outcome<Reply<meta::Attr>>> attr;
  metadata.hold_answers(true);
  filesystem.getattr(ino, deadline, io.get_executor(), [&](Outcome<Reply<meta::Attr>> out) { attr = std::move(out); });
  io.restart();
  io.run();
  ASSERT_EQ(metadata.held(), 1u);
  metadata.hold_answers(false);
  ASSERT_TRUE(flush(handle).ok());
  metadata.release_answers();
  io.restart();
  io.run();
  ASSERT_TRUE(attr && attr->ok() && attr->value.ok());
  EXPECT_EQ(attr->value.value.size, 3u);
}

TEST_F(FilesystemTest, AWriteAfterAnAppendLiesOverIt) {  // read-your-writes
  const meta::Ino ino = make("f");
  const Handle appender = opened(ino, appending);
  const Handle plain = opened(ino);
  ASSERT_TRUE(write(appender, 0, text("abcdef")).ok());
  ASSERT_TRUE(write(plain, 2, text("XY")).ok());
  ASSERT_TRUE(write(appender, 0, text("gh")).ok());
  const auto before = read(plain, 0, 100);
  ASSERT_TRUE(before.ok() && before.value.ok());
  EXPECT_EQ(before.value.value, text("abXYefgh"));
  ASSERT_TRUE(flush(plain).ok());
  const auto after = read(plain, 0, 100);
  ASSERT_TRUE(after.ok() && after.value.ok());
  EXPECT_EQ(after.value.value, text("abXYefgh"));
  EXPECT_EQ(committed_size(ino), 8u);
}

TEST_F(FilesystemTest, ASizeChangeAndAPunchLandAfterEarlierAppends) {  // D.7 to D.9
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, text("abcdef")).ok());
  meta::SetAttr set;
  set.size = 4;
  ASSERT_TRUE(await<meta::Attr>([&](auto done) { filesystem.setattr(ino, set, alice, deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(write(handle, 0, text("gh")).ok());
  ASSERT_TRUE(await<meta::Attr>([&](auto done) { filesystem.punch(ino, 3, 2, alice, deadline, io.get_executor(), done); }).ok());
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, (data::Bytes{'a', 'b', 'c', 0, 0, 'h'}));
}

TEST_F(FilesystemBoundTest, AnAppendPastTheBoundFlushesFirst) {  // decision 15
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, pattern(4096, 1)).ok());
  ASSERT_TRUE(write(handle, 0, pattern(4096, 2)).ok());
  EXPECT_EQ(filesystem.dirty_bytes(), 8192u);
  EXPECT_EQ(committed_size(ino), 0u);
  const auto wrote = write(handle, 0, pattern(10, 3));
  ASSERT_TRUE(wrote.ok() && wrote.value.ok());
  EXPECT_EQ(committed_size(ino), 8192u);
  EXPECT_EQ(filesystem.dirty_bytes(), 10u);
}

TEST_F(FilesystemTest, AStaleFileTakesItsAppends) {  // C.6
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, appending);
  ASSERT_TRUE(write(handle, 0, pattern(2000, 1)).ok());
  metadata.rebirth(ino);
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok());
  EXPECT_EQ(flushed.value.error, Error::stale);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, AnOpenFileOutlivesItsLastName) {  // K.9
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(await<Nothing>([&](auto done) { filesystem.unlink(root_ino, "f", alice, deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(write(handle, 0, text("still here")).ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok() && flushed.value.ok());
  const auto got = read(handle, 0, 100);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, text("still here"));
  const auto released = release(handle);
  ASSERT_TRUE(released.ok() && released.value.ok());
  // The last hold went with the release: the inode is freed.
  const auto attr = getattr(ino);
  ASSERT_TRUE(attr.ok());
  EXPECT_EQ(attr.value.error, Error::stale);
}

TEST_F(FilesystemTest, ReleaseFlushesFirst) {  // D.11
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("closed")).ok());
  const auto released = release(handle);
  ASSERT_TRUE(released.ok() && released.value.ok());
  EXPECT_EQ(committed_size(ino), 6u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, AStaleFileTakesItsBuffer) {  // C.6
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(await<Nothing>([&](auto done) { filesystem.unlink(root_ino, "f", alice, deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(write(handle, 0, text("lost")).ok());
  // The session's holds go behind its back, as when it is ended by the cluster: the inode is freed.
  ASSERT_TRUE(await<Nothing>([&](auto done) { metadata.end_session(session, deadline, io.get_executor(), done); }).ok());
  const auto flushed = flush(handle);
  ASSERT_TRUE(flushed.ok());
  EXPECT_EQ(flushed.value.error, Error::stale);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, ACutterThatDoesNotCoverTheBytesFailsTheFlush) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abcdef")).ok());
  cutter.answer = std::vector<uint64_t>{2, 2};
  const auto flushed = flush(handle);
  EXPECT_EQ(flushed.fault, Fault::failed);
  EXPECT_EQ(filesystem.dirty_bytes(), 6u);
  cutter.answer.reset();
  ASSERT_TRUE(flush(handle).ok());
  EXPECT_EQ(committed_size(ino), 6u);
}

TEST_F(FilesystemTest, AFlushPastItsDeadlineTimesOutAndKeepsTheBytes) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("slow")).ok());
  pieces.hold(true);
  std::optional<Outcome<Reply<Nothing>>> flushed;
  filesystem.flush(handle, std::chrono::milliseconds(100), io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  io.restart();
  io.run();
  EXPECT_FALSE(flushed.has_value());
  time.advance(std::chrono::milliseconds(200));
  pieces.hold(false);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_TRUE(flushed.has_value());
  EXPECT_EQ(flushed->fault, Fault::timed_out);
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
  EXPECT_EQ(committed_size(ino), 0u);
}

TEST_F(FilesystemTest, AnEarlierDeadlineJoiningAFlushBringsItIn) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  pieces.hold(true);
  std::vector<Outcome<Reply<Nothing>>> answers;
  const auto keep = [&](Outcome<Reply<Nothing>> out) { answers.push_back(std::move(out)); };
  filesystem.flush(handle, std::chrono::seconds(60), io.get_executor(), keep);
  io.restart();
  io.run();
  filesystem.flush(handle, std::chrono::milliseconds(100), io.get_executor(), keep);
  io.restart();
  io.run();
  time.advance(std::chrono::milliseconds(200));
  pieces.hold(false);
  pieces.release();
  io.restart();
  io.run();
  ASSERT_EQ(answers.size(), 2u);
  EXPECT_EQ(answers[0].fault, Fault::timed_out);
  EXPECT_EQ(answers[1].fault, Fault::timed_out);
  EXPECT_EQ(filesystem.dirty_bytes(), 3u);
}

TEST_F(FilesystemTest, StopCommitsEndsTheSessionAndRefusesLaterCalls) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("final")).ok());
  const auto stopped = await<Nothing>([&](auto done) { filesystem.stop(deadline, io.get_executor(), done); });
  ASSERT_TRUE(stopped.ok() && stopped.value.ok()) << stopped.message;
  EXPECT_EQ(committed_size(ino), 5u);
  const auto got = read(handle, 0, 10);
  EXPECT_EQ(got.fault, Fault::cancelled);
  const auto attr = getattr(ino);
  EXPECT_EQ(attr.fault, Fault::cancelled);
  const auto again = await<Nothing>([&](auto done) { filesystem.stop(deadline, io.get_executor(), done); });
  EXPECT_EQ(again.fault, Fault::cancelled);
}

// Write-back by age (M.4), at the default dirty_age.
constexpr std::chrono::milliseconds age = std::chrono::seconds(30);
constexpr std::chrono::milliseconds moment{1};

TEST_F(FilesystemTest, BytesNeverSyncedAreWrittenBackAtTheirAge) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  tasks.pass(age - moment);
  EXPECT_EQ(committed_size(ino), 0u);
  tasks.pass(moment);
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, AppendedBytesAreWrittenBackAtTheirAge) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino, OpenFlags{true, true, true, false});
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  tasks.pass(age);
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemTest, LaterWritesDoNotPutAWriteBackOff) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  tasks.pass(age - moment);
  ASSERT_TRUE(write(handle, 3, text("de")).ok());
  tasks.pass(moment);
  EXPECT_EQ(committed_size(ino), 5u);
}

TEST_F(FilesystemTest, AnAgeRunsFromTheFirstWriteAfterAFlush) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  tasks.pass(age / 2);
  ASSERT_TRUE(flush(handle).ok());
  ASSERT_TRUE(write(handle, 3, text("de")).ok());
  tasks.pass(age - moment);
  EXPECT_EQ(committed_size(ino), 3u);
  tasks.pass(moment);
  EXPECT_EQ(committed_size(ino), 5u);
}

TEST_F(FilesystemTest, EachFileIsWrittenBackAtItsOwnAge) {  // M.4
  const meta::Ino first = make("f");
  const meta::Ino second = make("g");
  const Handle one = opened(first);
  const Handle two = opened(second);
  ASSERT_TRUE(write(one, 0, text("abc")).ok());
  tasks.pass(age / 2);
  ASSERT_TRUE(write(two, 0, text("de")).ok());
  tasks.pass(age / 2);
  EXPECT_EQ(committed_size(first), 3u);
  EXPECT_EQ(committed_size(second), 0u);
  tasks.pass(age / 2);
  EXPECT_EQ(committed_size(second), 2u);
}

fs::Limits short_retry_limits() {
  fs::Limits limits;
  limits.dirty_retry_longest = age * 3;
  return limits;
}

class FilesystemRetryTest : public FilesystemTest {
 protected:
  FilesystemRetryTest() : FilesystemTest(short_retry_limits()) {}
};

// The waits: the age, twice it, then the longest, three times it; and the age again after a success.
TEST_F(FilesystemRetryTest, AFailedWriteBackIsTriedAgainAfterAGrowingWait) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.fail_next(Fault::unavailable, 3);
  tasks.pass(age);
  EXPECT_EQ(pieces.puts, 1);
  int puts = 1;
  for (const int wait : {1, 2, 3}) {
    tasks.pass(age * wait - moment);
    EXPECT_EQ(pieces.puts, puts) << wait;
    EXPECT_EQ(committed_size(ino), 0u) << wait;
    tasks.pass(moment);
    EXPECT_EQ(pieces.puts, ++puts) << wait;
  }
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  ASSERT_TRUE(write(handle, 5, text("x")).ok());
  tasks.pass(age);
  EXPECT_EQ(committed_size(ino), 6u);
}

TEST_F(FilesystemTest, WhatAWriteBackDropsIsToldOnceByTheNextFlush) {  // A.6, M.36
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  metadata.refuse_bytes(Error::io);
  tasks.pass(age);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_EQ(flush(handle).fault, Fault::failed);
  const auto again = flush(handle);
  EXPECT_TRUE(again.ok() && again.value.ok());
}

// The write-back's own deadline is not the fsync's that joins it.
TEST_F(FilesystemTest, AFlushThatJoinsAWriteBackHasItsOwnDeadline) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.hold(true);
  tasks.pass(age);
  ASSERT_EQ(pieces.held(), 1u);
  time.advance(fs::Limits{}.write_back_call - std::chrono::seconds(1));
  std::optional<Outcome<Reply<Nothing>>> flushed;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  tasks.drain();
  time.advance(std::chrono::seconds(2));
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  ASSERT_TRUE(flushed.has_value());
  EXPECT_TRUE(flushed->ok() && flushed->value.ok()) << flushed->message;
  EXPECT_EQ(committed_size(ino), 5u);
}

TEST_F(FilesystemTest, BytesDueWhileAFlushRunsAreWrittenBackAfterIt) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("abc")).ok());
  pieces.hold(true);
  std::optional<Outcome<Reply<Nothing>>> flushed;
  filesystem.flush(handle, age * 4, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  tasks.drain();
  ASSERT_TRUE(write(handle, 3, text("de")).ok());
  tasks.pass(age * 2);
  EXPECT_FALSE(flushed.has_value());
  EXPECT_EQ(pieces.puts, 1);
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  ASSERT_TRUE(flushed && flushed->ok() && flushed->value.ok());
  tasks.pass(moment);
  EXPECT_EQ(committed_size(ino), 5u);
}

TEST_F(FilesystemTest, NoWriteBackRunsOnceTheFilesystemHasStoppedAndGone) {
  auto own = std::make_unique<fs::Filesystem>(fs::Ports{metadata, pieces, hash, cutter, pins, own_locks.locks}, time, tasks.schedule(), strand, session,
                                              fs::Limits{}, dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs"));
  const meta::Ino ino = make("f");
  const auto handle = await<Handle>([&](auto done) { own->open(ino, read_write, alice, deadline, io.get_executor(), done); });
  ASSERT_TRUE(handle.ok() && handle.value.ok());
  ASSERT_TRUE(await<uint64_t>([&](auto done) { own->write(handle.value.value, 0, text("hello"), deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(await<Nothing>([&](auto done) { own->stop(deadline, io.get_executor(), done); }).ok());
  EXPECT_EQ(committed_size(ino), 5u);
  own.reset();
  tasks.pass(age * 2);
  EXPECT_EQ(pieces.puts, 1);
}

TEST_F(FilesystemTest, AWriteBackSettingOfZeroIsRefused) {  // law 2
  const auto build = [&](fs::Limits limits) {
    fs::Filesystem built(fs::Ports{metadata, pieces, hash, cutter, pins, own_locks.locks}, time, tasks.schedule(), strand, session, limits,
                         dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs"));
  };
  EXPECT_NO_THROW(build(fs::Limits{}));
  for (const auto setting : {&fs::Limits::dirty_age, &fs::Limits::dirty_retry_longest, &fs::Limits::write_back_call}) {
    fs::Limits limits;
    limits.*setting = std::chrono::milliseconds(0);
    EXPECT_THROW(build(limits), std::invalid_argument);
  }
}

TEST_F(FilesystemTest, AnEngineThatDidNotDecideIsPassedOn) {  // C.5, C.7
  const meta::Ino ino = make("f");
  metadata.fail_next(Fault::unavailable);
  const auto out = open(ino);
  EXPECT_EQ(out.fault, Fault::unavailable);
  metadata.fail_next(Fault::timed_out);
  const auto attr = getattr(ino);
  EXPECT_EQ(attr.fault, Fault::timed_out);
}

// The write levels (M.4): the mount cut off from the pieces' other copies.
class FilesystemSpreadTest : public FilesystemTest {
 protected:
  explicit FilesystemSpreadTest(fs::Limits limits = fs::Limits{}) : FilesystemTest(limits) {}

  static Fault fault_of(const Outcome<Reply<Nothing>>& out) { return out.fault; }
  static bool good(const Outcome<Reply<Nothing>>& out) { return out.ok() && out.value.ok(); }
  // A flush by another mount of the same cluster, which never wrote the file.
  Outcome<Reply<Nothing>> flush_elsewhere(meta::Ino ino) {
    fs::Filesystem other(fs::Ports{metadata, pieces, hash, cutter, pins, other_locks.locks}, time, tasks.schedule(), strand, session + 1, fs::Limits{},
                         dannan::status::ScopedLogger(std::make_shared<dannan::status::NullSink>(), "fs"));
    const auto handle = await<Handle>([&](auto done) { other.open(ino, read_write, alice, deadline, io.get_executor(), done); });
    EXPECT_TRUE(handle.ok() && handle.value.ok());
    const auto out = await<Nothing>([&](auto done) { other.flush(handle.value.value, deadline, io.get_executor(), done); });
    EXPECT_TRUE(good(await<Nothing>([&](auto done) { other.release(handle.value.value, deadline, io.get_executor(), done); })));
    EXPECT_TRUE(good(await<Nothing>([&](auto done) { other.stop(deadline, io.get_executor(), done); })));
    return out;
  }
};

TEST_F(FilesystemSpreadTest, CutOffAWriteBackCommitsAndAsksForNoCopies) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  pieces.cut_off();
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  tasks.pass(age);
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_TRUE(pieces.spreads.empty());
}

TEST_F(FilesystemSpreadTest, CutOffAFlushFailsEachTimeAndKeepsTheDataUntilTheCopiesCome) {  // M.4, D.11
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  pieces.cut_off();
  const data::Bytes bytes = pattern(3000, 1);
  ASSERT_TRUE(write(handle, 0, bytes).ok());
  EXPECT_EQ(fault_of(flush(handle)), Fault::timed_out);
  EXPECT_EQ(committed_size(ino), 3000u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_EQ(read(handle, 0, 4096).value.value, bytes);
  EXPECT_EQ(fault_of(flush(handle)), Fault::timed_out) << "saved was said of pieces still short";
  EXPECT_EQ(pieces.puts, 3) << "what is committed was put again";
  pieces.copies_come();
  EXPECT_TRUE(good(flush(handle)));
  ASSERT_FALSE(pieces.spreads.empty());
  EXPECT_EQ(pieces.spreads.back().size(), 3u);
  // Known to be spread, they are not asked after again.
  const size_t asked = pieces.spreads.size();
  EXPECT_TRUE(good(flush(handle)));
  EXPECT_EQ(pieces.spreads.size(), asked);
}

TEST_F(FilesystemSpreadTest, CutOffAReleaseSucceedsAndALaterFlushStillTells) {  // D.7, M.4
  const meta::Ino ino = make("f");
  pieces.cut_off();
  const Handle first = opened(ino);
  ASSERT_TRUE(write(first, 0, text("hello")).ok());
  EXPECT_TRUE(good(release(first)));
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_TRUE(pieces.spreads.empty());
  const Handle second = opened(ino);
  EXPECT_EQ(fault_of(flush(second)), Fault::timed_out);
}

TEST_F(FilesystemSpreadTest, AFlushAsksAfterWhatAnotherMountWrote) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  pieces.cut_off();
  ASSERT_TRUE(write(handle, 0, text("near")).ok());
  // Past a hole longer than one plan of extents.
  ASSERT_TRUE(write(handle, 3 * meta::extents_range_max, text("far")).ok());
  tasks.pass(age);
  ASSERT_EQ(committed_size(ino), 3 * meta::extents_range_max + 3);
  EXPECT_EQ(fault_of(flush_elsewhere(ino)), Fault::timed_out);
  pieces.copies_come();
  pieces.spreads.clear();
  EXPECT_TRUE(good(flush_elsewhere(ino)));
  std::vector<uint64_t> places;
  for (const auto& spread : pieces.spreads) {
    for (const data::LaidPiece& piece : spread) places.push_back(piece.place.offset);
  }
  EXPECT_EQ(places, (std::vector<uint64_t>{0, 3 * meta::extents_range_max}));
}

TEST_F(FilesystemSpreadTest, AFlushDoesNotAskAfterWhatWasWrittenOver) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("one")).ok());
  tasks.pass(age);
  ASSERT_TRUE(write(handle, 0, text("two")).ok());
  ASSERT_TRUE(good(flush(handle)));
  ASSERT_EQ(pieces.spreads.size(), 1u);
  ASSERT_EQ(pieces.spreads[0].size(), 1u);
  EXPECT_EQ(pieces.spreads[0][0].object, metadata.space().extents(ino, 0, 3).value.extents.at(0).piece.object);
}

TEST_F(FilesystemSpreadTest, APieceNoLongerWhereItWasSendsTheFlushToTheExtents) {  // M.4
  for (const Fault gone : {Fault::conflict, Fault::not_found}) {
    const meta::Ino ino = make(gone == Fault::conflict ? "c" : "n");
    const Handle handle = opened(ino);
    ASSERT_TRUE(write(handle, 0, text("hello")).ok());
    tasks.pass(age);
    pieces.spreads.clear();
    pieces.fail_next(gone);
    EXPECT_TRUE(good(flush(handle)));
    EXPECT_EQ(pieces.spreads.size(), 2u) << "the extents were not asked after";
  }
}

TEST_F(FilesystemSpreadTest, APieceTheFileHasAndTheStoreDoesNotFailsTheFlush) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  tasks.pass(age);
  pieces.fail_next(Fault::not_found, 2);
  EXPECT_EQ(fault_of(flush(handle)), Fault::unavailable);
}

class FilesystemOneNodeTest : public FilesystemSpreadTest {
 protected:
  FilesystemOneNodeTest() : FilesystemSpreadTest(one_node()) {}
  static fs::Limits one_node() {
    fs::Limits limits;
    limits.level = fs::Level::one_node;
    return limits;
  }
};

TEST_F(FilesystemOneNodeTest, AFlushEndsWithTheCommit) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  pieces.cut_off();
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  EXPECT_TRUE(good(flush(handle)));
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_TRUE(pieces.spreads.empty());
}

class FilesystemOwedTest : public FilesystemSpreadTest {
 protected:
  FilesystemOwedTest() : FilesystemSpreadTest(few_owed()) {}
  static fs::Limits few_owed() {
    fs::Limits limits;
    limits.owed = 2;
    return limits;
  }
};

TEST_F(FilesystemOwedTest, PastTheBoundTheExtentsAreAskedInstead) {  // M.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  pieces.cut_off();
  ASSERT_TRUE(write(handle, 0, pattern(5000, 1)).ok());
  EXPECT_EQ(fault_of(flush(handle)), Fault::timed_out);
  EXPECT_EQ(fault_of(flush(handle)), Fault::timed_out);
  pieces.copies_come();
  pieces.spreads.clear();
  EXPECT_TRUE(good(flush(handle)));
  std::set<uint64_t> places;
  for (const auto& spread : pieces.spreads) {
    for (const data::LaidPiece& piece : spread) places.insert(piece.place.offset);
  }
  EXPECT_EQ(places, (std::set<uint64_t>{0, 1024, 2048, 3072, 4096}));
}

class FilesystemLockTest : public FilesystemTest {
 protected:
  using Answered = std::optional<Outcome<Reply<Nothing>>>;

  static fs::LockAsk ask(lock::Holder holder, lock::Mode mode, uint64_t first = 0, uint64_t last = lock::last_byte) {
    return {holder, 11, {first, last, mode}};
  }
  Outcome<Reply<Nothing>> set_lock(Handle handle, fs::LockAsk what) {
    return await<Nothing>([&](auto done) { filesystem.set_lock(handle, what, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<Nothing>> drop_lock(Handle handle, lock::Holder holder, uint64_t first = 0, uint64_t last = lock::last_byte) {
    return await<Nothing>([&](auto done) { filesystem.drop_lock(handle, holder, first, last, deadline, io.get_executor(), done); });
  }
  Outcome<Reply<Nothing>> close(Handle handle, lock::Holder holder) {
    return await<Nothing>([&](auto done) { filesystem.close(handle, holder, deadline, io.get_executor(), done); });
  }
  bool locked(Handle handle, fs::LockAsk what) {
    const auto out = set_lock(handle, what);
    return out.ok() && out.value.ok();
  }
  meta::InodeRef ref(meta::Ino ino) { return {ino, getattr(ino).value.value.generation}; }
  // What the other mount is told when it asks for a write lock.
  Fault other_asks(meta::Ino ino, uint64_t first = 0, uint64_t last = lock::last_byte) {
    const lock::Want want{ref(ino), process, 12, {first, last, lock::Mode::write}};
    std::optional<Fault> got;
    other_locks.locks.try_lock(want, deadline, io.get_executor(), [&](Outcome<> out) { got = out.fault; });
    tasks.drain();
    EXPECT_TRUE(got.has_value()) << "never answered";
    return got.value_or(Fault::failed);
  }
  // Another mount ends this one's lease, and this one finds out.
  void lose_lease() {
    own_locks.end_lease();
    tasks.pass(std::chrono::seconds(11));
  }

  const lock::Holder process{lock::Kind::record, 1};
  const lock::Holder another{lock::Kind::record, 2};
  const lock::Holder description{lock::Kind::flock, 1};
};

TEST_F(FilesystemLockTest, AWriteLockGivenUpCommitsTheFileFirst) {  // M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  EXPECT_EQ(other_asks(ino), Fault::conflict);
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  EXPECT_EQ(committed_size(ino), 0u);
  const auto out = drop_lock(handle, process);
  ASSERT_TRUE(out.ok() && out.value.ok()) << out.message;
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(own_locks.fence.publishes, 1);
  EXPECT_EQ(other_asks(ino), Fault::none);
}

TEST_F(FilesystemLockTest, AWriteLockTurnedIntoAReadLockCommitsTheFileFirst) {  // M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.fail_next(Fault::unavailable);
  EXPECT_FALSE(locked(handle, ask(process, lock::Mode::read)));
  EXPECT_EQ(cluster.table(ref(ino)).owners().size(), 1u);
  EXPECT_EQ(committed_size(ino), 0u);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::read)));
  EXPECT_EQ(committed_size(ino), 5u);
}

TEST_F(FilesystemLockTest, AnUnlockWhoseFlushFailsKeepsTheLockAndTheBytes) {  // M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.fail_next(Fault::unavailable);
  EXPECT_EQ(drop_lock(handle, process).fault, Fault::unavailable);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  EXPECT_EQ(other_asks(ino), Fault::conflict);
  EXPECT_TRUE(drop_lock(handle, process).ok());
  EXPECT_EQ(other_asks(ino), Fault::none);
}

TEST_F(FilesystemLockTest, ARecordLockNeedsTheAccessItIsFor) {
  const meta::Ino ino = make("f");
  const Handle reader = opened(ino, OpenFlags{true, false, false, false});
  const Handle writer = opened(ino, OpenFlags{false, true, false, false});
  EXPECT_EQ(set_lock(reader, ask(process, lock::Mode::write)).value.error, Error::bad_handle);
  EXPECT_EQ(set_lock(writer, ask(process, lock::Mode::read)).value.error, Error::bad_handle);
  EXPECT_TRUE(locked(reader, ask(process, lock::Mode::read)));
  EXPECT_TRUE(locked(reader, ask(description, lock::Mode::write)));
}

TEST_F(FilesystemLockTest, ACloseGivesUpItsProcessesRecordLocksAndNoOthers) {  // P.2
  const meta::Ino ino = make("f");
  const Handle first = opened(ino);
  const Handle second = opened(ino);
  ASSERT_TRUE(locked(first, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(locked(first, ask(another, lock::Mode::write, 10, 19)));
  ASSERT_TRUE(close(second, process).ok());
  EXPECT_EQ(other_asks(ino, 0, 9), Fault::none);
  EXPECT_EQ(other_asks(ino, 10, 19), Fault::conflict);
}

TEST_F(FilesystemLockTest, ACloseThatCannotCommitDropsWhatWasUnderTheLockAndKeepsTheRest) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(write(handle, 0, text("locked")).ok());
  ASSERT_TRUE(write(handle, 100, text("free")).ok());
  pieces.fail_next(Fault::failed);
  EXPECT_EQ(close(handle, process).fault, Fault::failed);
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
  EXPECT_EQ(other_asks(ino, 0, 9), Fault::none);
  // The handle that closed has been told; the other is told once.
  EXPECT_TRUE(flush(handle).ok());
  EXPECT_EQ(flush(bystander).fault, Fault::failed);
  EXPECT_TRUE(flush(bystander).ok());
  const auto got = read(handle, 0, 6);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, data::Bytes(6, 0));
  EXPECT_EQ(committed_size(ino), 104u);
}

TEST_F(FilesystemLockTest, ACloseTheClusterDidNotDecideKeepsTheLocks) {  // C.7
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.fail_next(Fault::unavailable);
  EXPECT_EQ(close(handle, process).fault, Fault::unavailable);
  EXPECT_EQ(other_asks(ino), Fault::conflict);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  EXPECT_TRUE(close(handle, process).ok());
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(other_asks(ino), Fault::none);
}

TEST_F(FilesystemLockTest, AReleaseGivesUpWhatWasLockedThroughTheHandle) {  // P.2
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(description, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  ASSERT_TRUE(release(handle).ok());
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(cluster.table(ref(ino)).owners().size(), 0u);
}

TEST_F(FilesystemLockTest, AnFsyncUnderAWriteLockRaisesTheFence) {  // M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  dagda::heads::NodeId node;
  node.bytes.fill(1);
  own_locks.fence.advance({{node, 5}});
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::read)));
  ASSERT_TRUE(flush(handle).ok());
  EXPECT_EQ(own_locks.fence.publishes, 0);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(flush(handle).ok());
  EXPECT_EQ(cluster.table(ref(ino)).fence(), (dagda::heads::HeadClock{{node, 5}}));
  own_locks.fence.cut_off = true;
  Answered cut;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { cut = std::move(out); });
  tasks.pass(std::chrono::seconds(6));
  ASSERT_TRUE(cut.has_value());
  EXPECT_FALSE(cut->ok());
}

TEST_F(FilesystemLockTest, ALostLockFailsEveryHandleThatTookItUntilReleased) {  // P.5
  const meta::Ino ino = make("f");
  const Handle first = opened(ino);
  const Handle second = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(first, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(locked(second, ask(process, lock::Mode::write, 10, 19)));
  ASSERT_TRUE(write(first, 0, text("under")).ok());
  lose_lease();
  // Seen first by the process's close of its other descriptor.
  EXPECT_EQ(close(second, process).fault, Fault::failed);
  EXPECT_EQ(read(first, 0, 5).fault, Fault::failed);
  EXPECT_EQ(write(first, 0, text("x")).fault, Fault::failed);
  EXPECT_EQ(flush(first).fault, Fault::failed);
  EXPECT_EQ(set_lock(first, ask(process, lock::Mode::write)).fault, Fault::failed);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_TRUE(read(bystander, 0, 5).ok());
  EXPECT_EQ(flush(bystander).fault, Fault::failed);
  EXPECT_TRUE(flush(bystander).ok());
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_TRUE(locked(bystander, ask(process, lock::Mode::write)));
  EXPECT_TRUE(release(first).ok());
}

TEST_F(FilesystemLockTest, AFlushByAnotherHandleCommitsNothingOfALostLock) {  // M.16
  const meta::Ino ino = make("f");
  const Handle holder = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(holder, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(write(holder, 0, text("under")).ok());
  lose_lease();
  EXPECT_EQ(flush(bystander).fault, Fault::failed);
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemLockTest, AWriteInDoubtIsNotSentAgainOnceItsLockHasGone) {  // M.16, M.36
  const meta::Ino ino = make("f");
  const Handle holder = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(holder, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(write(holder, 0, text("under")).ok());
  metadata.seen_now.emplace();
  metadata.lose_next();
  EXPECT_EQ(flush(holder).fault, Fault::timed_out);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  lose_lease();
  EXPECT_EQ(flush(bystander).fault, Fault::failed);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_TRUE(flush(bystander).ok());
  EXPECT_EQ(metadata.writes_first_sent.size(), 1u);
}

TEST_F(FilesystemLockTest, NothingIsCommittedWhileTheLeaseIsInDoubt) {  // M.16, C.7
  const meta::Ino ino = make("f");
  const Handle holder = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(holder, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(holder, 0, text("under")).ok());
  own_locks.registers.cut_off = true;
  tasks.pass(std::chrono::seconds(31));
  Answered through_holder;
  Answered through_bystander;
  filesystem.stands(holder, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { through_holder = std::move(out); });
  filesystem.flush(bystander, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { through_bystander = std::move(out); });
  tasks.drain();
  EXPECT_FALSE(through_holder.has_value());
  EXPECT_FALSE(through_bystander.has_value());
  tasks.pass(std::chrono::seconds(6));
  ASSERT_TRUE(through_holder && through_bystander);
  EXPECT_EQ(through_holder->fault, Fault::unavailable);
  EXPECT_EQ(through_bystander->fault, Fault::unavailable);
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  own_locks.registers.cut_off = false;
  tasks.pass(std::chrono::seconds(11));
  EXPECT_TRUE(flush(holder).ok());
  EXPECT_EQ(committed_size(ino), 5u);
}

// The write-back's check of the lock ends undecided at its deadline, and it is tried again.
TEST_F(FilesystemLockTest, AWriteBackUnderALeaseInDoubtIsTriedAgain) {  // M.4, M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("under")).ok());
  own_locks.registers.cut_off = true;
  tasks.pass(age + fs::Limits{}.write_back_call + std::chrono::seconds(1));
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 5u);
  own_locks.registers.cut_off = false;
  tasks.pass(age);
  EXPECT_EQ(committed_size(ino), 5u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemLockTest, ALockLostWhileTheFileIsCommittedStopsTheRest) {  // M.16
  const meta::Ino ino = make("f");
  const Handle holder = opened(ino);
  const Handle bystander = opened(ino);
  ASSERT_TRUE(locked(holder, ask(process, lock::Mode::write, 0, 1023)));
  ASSERT_TRUE(write(holder, 0, pattern(3000, 1)).ok());
  pieces.hold(true);
  Answered flushed;
  // Time enough to outlast the renewal below, so that the lock's end is what stops it.
  filesystem.flush(bystander, std::chrono::seconds(60), io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  tasks.drain();
  ASSERT_EQ(pieces.held(), 1u);
  own_locks.end_lease();
  tasks.pass(std::chrono::seconds(11));
  EXPECT_EQ(read(holder, 0, 5).fault, Fault::failed);
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  ASSERT_TRUE(flushed.has_value());
  EXPECT_EQ(flushed->fault, Fault::failed);
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 3000u - 1024u);
  EXPECT_EQ(pins.count(session), 0u);
  (void)flush(bystander);
  EXPECT_EQ(committed_size(ino), 3000u);
  const auto got = read(bystander, 0, 1024);
  ASSERT_TRUE(got.ok() && got.value.ok());
  EXPECT_EQ(got.value.value, data::Bytes(1024, 0));
}

TEST_F(FilesystemLockTest, AppendsGoOnlyWithALockThatReachesTheEnd) {
  const meta::Ino bounded = make("bounded");
  const meta::Ino whole = make("whole");
  const Handle kept = opened(bounded, appending);
  const Handle dropped = opened(whole, appending);
  ASSERT_TRUE(locked(kept, ask(process, lock::Mode::write, 0, 9)));
  ASSERT_TRUE(locked(dropped, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(kept, 0, text("kept")).ok());
  ASSERT_TRUE(write(dropped, 0, text("gone!")).ok());
  lose_lease();
  EXPECT_EQ(read(kept, 0, 1).fault, Fault::failed);
  EXPECT_EQ(read(dropped, 0, 1).fault, Fault::failed);
  EXPECT_EQ(filesystem.dirty_bytes(), 4u);
}

TEST_F(FilesystemLockTest, AWaitIsGrantedInterruptedOrEndedByStop) {  // P.4
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_EQ(other_asks(ino), Fault::none);
  EXPECT_EQ(set_lock(handle, ask(process, lock::Mode::write)).fault, Fault::conflict);
  std::vector<Answered> answers(3);
  const auto wait = [&](size_t at, lock::Holder holder) {
    return filesystem.wait_lock(handle, ask(holder, lock::Mode::read), deadline, io.get_executor(),
                                [&answers, at](Outcome<Reply<Nothing>> out) { answers[at] = std::move(out); });
  };
  const auto ticket = wait(0, process);
  wait(1, another);
  tasks.drain();
  EXPECT_FALSE(answers[0] || answers[1]);
  filesystem.interrupt_lock(ticket);
  tasks.drain();
  ASSERT_TRUE(answers[0].has_value());
  EXPECT_EQ(answers[0]->fault, Fault::cancelled);
  other_locks.locks.unlock(ref(ino), process, 0, lock::last_byte, deadline, io.get_executor(), [](Outcome<>) {});
  tasks.drain();
  ASSERT_TRUE(answers[1].has_value());
  EXPECT_TRUE(answers[1]->ok());
  // Another process of this mount now stands in the way of a writer, which stop ends.
  filesystem.wait_lock(handle, ask(process, lock::Mode::write), deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { answers[2] = std::move(out); });
  tasks.drain();
  EXPECT_FALSE(answers[2].has_value());
  ASSERT_TRUE(await<Nothing>([&](auto done) { filesystem.stop(deadline, io.get_executor(), done); }).ok());
  ASSERT_TRUE(answers[2].has_value());
  EXPECT_EQ(answers[2]->fault, Fault::cancelled);
}

TEST_F(FilesystemLockTest, ALockGrantedAfterItsHandleWentIsGivenBack) {
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_EQ(other_asks(ino), Fault::none);
  Answered waited;
  filesystem.wait_lock(handle, ask(process, lock::Mode::write), deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { waited = std::move(out); });
  tasks.drain();
  ASSERT_TRUE(release(handle).ok());
  EXPECT_FALSE(waited.has_value());
  other_locks.locks.unlock(ref(ino), process, 0, lock::last_byte, deadline, io.get_executor(), [](Outcome<>) {});
  tasks.drain();
  ASSERT_TRUE(waited.has_value());
  EXPECT_EQ(waited->value.error, Error::bad_handle);
  EXPECT_EQ(cluster.table(ref(ino)).owners().size(), 0u);
}

TEST_F(FilesystemLockTest, EveryHandleOfTheLastFoundingFailsAndNothingItWroteIsCommitted) {  // decision 109
  const meta::Ino ino = make("f");
  const Handle writer = opened(ino);
  const Handle reader = opened(make("g"));
  ASSERT_TRUE(write(writer, 0, text("lost")).ok());
  filesystem.founded();
  tasks.drain();
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
  EXPECT_EQ(flush(writer).fault, Fault::failed);
  EXPECT_EQ(flush(writer).fault, Fault::failed) << "a handle of the last founding stands again";
  EXPECT_EQ(write(writer, 0, text("more")).fault, Fault::failed);
  EXPECT_EQ(read(reader, 0, 1).fault, Fault::failed);
  EXPECT_EQ(set_lock(reader, ask(process, lock::Mode::read)).fault, Fault::failed);
  const Handle fresh = opened(ino);
  (void)release(writer);
  EXPECT_EQ(committed_size(ino), 0u);
  ASSERT_TRUE(write(fresh, 0, text("kept")).ok());
  const auto flushed = flush(fresh);
  EXPECT_TRUE(flushed.ok() && flushed.value.ok()) << flushed.message;
  EXPECT_EQ(committed_size(ino), 4u);
  EXPECT_EQ(read(reader, 0, 1).fault, Fault::failed);
}

TEST_F(FilesystemLockTest, AFlushUnderWayLaysNothingInAnotherFounding) {  // decision 109
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(write(handle, 0, pattern(3000, 1)).ok());
  pieces.hold(true);
  Answered flushed;
  filesystem.flush(handle, deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { flushed = std::move(out); });
  tasks.drain();
  ASSERT_EQ(pieces.held(), 1u);
  filesystem.founded();
  tasks.drain();
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  ASSERT_TRUE(flushed.has_value());
  EXPECT_EQ(flushed->fault, Fault::failed);
  EXPECT_EQ(committed_size(ino), 0u);
  EXPECT_EQ(filesystem.dirty_bytes(), 0u);
}

TEST_F(FilesystemLockTest, AReadUnderWayFailsInAnotherFounding) {  // decision 109
  const Handle handle = opened(make("f"));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  ASSERT_TRUE(flush(handle).ok());
  pieces.hold(true);
  std::optional<Outcome<Reply<data::Bytes>>> got;
  filesystem.read(handle, 0, 5, deadline, io.get_executor(), [&](Outcome<Reply<data::Bytes>> out) { got = std::move(out); });
  tasks.drain();
  ASSERT_GT(pieces.held(), 0u);
  filesystem.founded();
  tasks.drain();
  pieces.hold(false);
  pieces.release();
  tasks.drain();
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(got->fault, Fault::failed);
}

TEST_F(FilesystemLockTest, AWaitForALockEndsAsFailedInAnotherFounding) {  // decision 109
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_EQ(other_asks(ino), Fault::none);
  Answered waited;
  filesystem.wait_lock(handle, ask(process, lock::Mode::write), deadline, io.get_executor(), [&](Outcome<Reply<Nothing>> out) { waited = std::move(out); });
  tasks.drain();
  EXPECT_FALSE(waited.has_value());
  filesystem.founded();
  tasks.drain();
  ASSERT_TRUE(waited.has_value());
  EXPECT_EQ(waited->fault, Fault::failed);
}

// M.15: a name the cluster decides is made under the lock on it, and confirmed before the answer.
class FilesystemNameTest : public FilesystemLockTest {
 protected:
  template <typename T>
  using Answered = std::shared_ptr<std::optional<Outcome<Reply<T>>>>;

  // The root's generation is left for the filesystem to find, as the kernel's first request leaves it.
  Answered<meta::Attr> start_make(const std::string& name, dannan::contract::Deadline by = deadline) {
    auto got = std::make_shared<std::optional<Outcome<Reply<meta::Attr>>>>();
    filesystem.make(
        root_ino, name, {meta::Type::regular, 0644, 0, ""}, alice, by, io.get_executor(), [got](Outcome<Reply<meta::Attr>> out) { *got = std::move(out); },
        fs::Decided::by_cluster);
    tasks.drain();
    return got;
  }
  Answered<Nothing> start_rename(const std::string& name, const std::string& new_name) {
    auto got = std::make_shared<std::optional<Outcome<Reply<Nothing>>>>();
    filesystem.rename(
        root_ino, name, root_ino, new_name, meta::RenameFlag::noreplace, alice, deadline, io.get_executor(),
        [got](Outcome<Reply<Nothing>> out) { *got = std::move(out); }, fs::Decided::by_cluster);
    tasks.drain();
    return got;
  }
  template <typename T>
  static bool succeeded(const Answered<T>& got) {
    return got->has_value() && (*got)->ok() && (*got)->value.ok();
  }
  template <typename T>
  static Fault fault_of(const Answered<T>& got) {
    return got->has_value() ? (*got)->fault : Fault::none;
  }
  lock::Place place(const std::string& name) { return {ref(root_ino), name}; }
  size_t owners(const std::string& name) { return cluster.table(place(name)).owners().size(); }
  bool exists(const std::string& name) {
    const auto found = await<meta::Attr>([&](auto done) { filesystem.lookup(root_ino, name, deadline, io.get_executor(), done); });
    return found.ok() && found.value.ok();
  }
  // The other mount asks for the name's lock and waits; set once it has it.
  std::shared_ptr<bool> other_waits_for(const std::string& name) {
    auto has = std::make_shared<bool>(false);
    other_locks.locks.lock({place(name), process, 12, {0, lock::last_byte, lock::Mode::write}}, io.get_executor(), [has](Outcome<> out) { *has = out.ok(); });
    tasks.drain();
    return has;
  }
  void other_gives_up(const std::string& name) {
    other_locks.locks.forget(place(name), process, deadline, io.get_executor(), [](Outcome<>) {});
    tasks.drain();
  }
};

TEST_F(FilesystemNameTest, ANameTheClusterDecidesIsMadeConfirmedAndItsLockGivenUp) {
  const auto got = start_make("f");
  ASSERT_TRUE(succeeded(got));
  EXPECT_TRUE(exists("f"));
  // The confirm publishes once, and giving the lock up once more.
  EXPECT_EQ(own_locks.fence.publishes, 2);
  EXPECT_EQ(owners("f"), 0u);
}

TEST_F(FilesystemNameTest, ANameDecidedHereAsksForNoLock) {
  make("f");
  EXPECT_EQ(own_locks.registers.changes, 0);
}

TEST_F(FilesystemNameTest, ANameLockedByAnotherNodeIsWaitedFor) {
  ASSERT_TRUE(*other_waits_for("f"));
  const auto got = start_make("f");
  EXPECT_FALSE(got->has_value());
  EXPECT_FALSE(exists("f"));
  other_gives_up("f");
  EXPECT_TRUE(succeeded(got));
}

TEST_F(FilesystemNameTest, ANameNotGrantedByTheDeadlineIsNotMade) {
  ASSERT_TRUE(*other_waits_for("f"));
  const auto got = start_make("f");
  tasks.pass(std::chrono::seconds(6));
  // Not unavailable, which the mount would try again.
  EXPECT_EQ(fault_of(got), Fault::timed_out);
  other_gives_up("f");
  tasks.pass(std::chrono::seconds(6));
  EXPECT_FALSE(exists("f"));
}

TEST_F(FilesystemNameTest, WithoutAMajorityNothingIsMade) {
  own_locks.registers.cut_off = true;
  const auto got = start_make("f");
  tasks.pass(std::chrono::seconds(6));
  EXPECT_EQ(fault_of(got), Fault::timed_out);
  EXPECT_FALSE(exists("f"));
}

TEST_F(FilesystemNameTest, ATakenNameIsRefusedAndItsLockGivenUp) {
  make("f");
  const auto got = start_make("f");
  ASSERT_TRUE(got->has_value() && (*got)->ok());
  EXPECT_EQ((*got)->value.error, Error::exists);
  EXPECT_EQ(owners("f"), 0u);
}

TEST_F(FilesystemNameTest, AMakeTheEngineDidNotDecideSaysSoAndGivesTheLockUp) {
  const lock::Place at = place("f");
  metadata.hold_answers(true);
  const auto got = start_make("f");
  // The directory's generation is with the engine; the make after it is to fail.
  ASSERT_EQ(metadata.held(), 1u);
  metadata.fail_next(Fault::unavailable);
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  EXPECT_EQ(fault_of(got), Fault::unavailable);
  EXPECT_EQ(cluster.table(at).owners().size(), 0u);
  EXPECT_FALSE(exists("f"));
}

TEST_F(FilesystemNameTest, AMakeWhoseLockWasTakenMeanwhileIsNotAnsweredAsMade) {
  metadata.hold_answers(true);
  const auto got = start_make("f", std::chrono::seconds(60));
  metadata.release_answers();
  tasks.drain();
  ASSERT_EQ(metadata.held(), 1u) << "the make is not with the engine";
  metadata.hold_answers(false);
  own_locks.registers.cut_off = true;
  const auto other_has = other_waits_for("f");
  ASSERT_FALSE(*other_has);
  tasks.pass(std::chrono::seconds(40));
  ASSERT_TRUE(*other_has);
  own_locks.registers.cut_off = false;
  metadata.release_answers();
  tasks.drain();
  EXPECT_EQ(fault_of(got), Fault::failed);
}

TEST_F(FilesystemNameTest, AMakeNoMajorityConfirmsTimesOut) {
  own_locks.fence.cut_off = true;
  const auto got = start_make("f");
  EXPECT_FALSE(got->has_value());
  tasks.pass(std::chrono::seconds(6));
  EXPECT_EQ(fault_of(got), Fault::timed_out);
}

TEST_F(FilesystemNameTest, TwoRequestsOfOneMountForANameTakeTurns) {
  metadata.hold_answers(true);
  const auto first = start_make("f");
  const auto second = start_make("f");
  metadata.release_answers();
  tasks.drain();
  EXPECT_EQ(metadata.held(), 1u) << "both makes are with the engine";
  metadata.hold_answers(false);
  metadata.release_answers();
  tasks.drain();
  EXPECT_TRUE(succeeded(first));
  ASSERT_TRUE(second->has_value() && (*second)->ok());
  EXPECT_EQ((*second)->value.error, Error::exists);
}

TEST_F(FilesystemNameTest, ARenameTheClusterDecidesLocksTheNewName) {
  make("f");
  ASSERT_TRUE(*other_waits_for("g"));
  const auto got = start_rename("f", "g");
  EXPECT_FALSE(got->has_value());
  EXPECT_TRUE(exists("f"));
  other_gives_up("g");
  ASSERT_TRUE(succeeded(got));
  EXPECT_TRUE(exists("g"));
  EXPECT_FALSE(exists("f"));
  EXPECT_EQ(owners("g"), 0u);
}

TEST_F(FilesystemNameTest, ANameTheEngineRefusesAsksForNoLock) {
  const auto got = start_make("a/b");
  ASSERT_TRUE(got->has_value() && (*got)->ok());
  EXPECT_NE((*got)->value.error, Error::none);
  EXPECT_EQ(own_locks.registers.changes, 0);
}

TEST_F(FilesystemLockTest, AFlushShortOfItsCopiesDoesNotRecordTheLock) {  // M.4, M.16
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  ASSERT_TRUE(locked(handle, ask(process, lock::Mode::write)));
  ASSERT_TRUE(write(handle, 0, text("hello")).ok());
  pieces.cut_off();
  EXPECT_EQ(flush(handle).fault, Fault::timed_out);
  EXPECT_EQ(own_locks.fence.publishes, 0);
  pieces.copies_come();
  const auto out = flush(handle);
  EXPECT_TRUE(out.ok() && out.value.ok()) << out.message;
  EXPECT_EQ(own_locks.fence.publishes, 1);
}

TEST_F(FilesystemLockTest, ATestReportsTheLockInTheWay) {  // P.3
  const meta::Ino ino = make("f");
  const Handle handle = opened(ino);
  using Found = std::optional<lock::Table::Conflict>;
  const auto test = [&] {
    return await<Found>([&](auto done) { filesystem.test_lock(handle, ask(process, lock::Mode::write), deadline, io.get_executor(), done); });
  };
  const auto none = test();
  ASSERT_TRUE(none.ok() && none.value.ok());
  EXPECT_FALSE(none.value.value.has_value());
  ASSERT_EQ(other_asks(ino, 3, 7), Fault::none);
  const auto found = test();
  ASSERT_TRUE(found.ok() && found.value.ok());
  EXPECT_TRUE(found.value.value.has_value());
}

}  // namespace
}  // namespace ath::test
