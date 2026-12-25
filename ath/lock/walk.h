//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// Finds the lock tables and leases that nobody will speak of again, by one walk of the names this node's
// own store keeps: those of a mount that died, and those a Collector was not told of or let go (decision
// 101). One is begun when the node starts, after a member is retired, and when a Collector let any go. Every node
// walks its own, so each register is come to by whichever of its replicas walks.
//
// A page at a time: the tables are read; a lease of their owners, or one kept on its own, that is not
// renewed for as long as a waiter would give it is ended; its locks are dropped; and the tables left with
// no owner are handed to the collector, whose answer the next page waits for. A lease is waited for once in
// a walk, however many tables name it. Every step is conditional, so any number of nodes may walk at once.
//
// A page that a majority did not answer for is taken again, after a wait that doubles.
//
// Thread safety: every member may be called from any thread. All state lives on the strand given; no lock
// is held. Answers are posted to the caller's executor. The owner destroys a Walk only after stop() has
// answered and the strand's executor has stopped running.

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "ath/lock/ports.h"
#include "dannan/contract/completion.h"
#include "dannan/status/log.h"

namespace ath::lock {

struct Walking {
  // How long a lease must stand unrenewed to be ended: Timing's period and margin, the same on every node.
  std::chrono::milliseconds lasts{33000};
  // One call to a register or the store.
  std::chrono::milliseconds call{5000};
  // The wait before a page is taken again, and what it doubles up to.
  std::chrono::milliseconds again{2000};
  std::chrono::milliseconds longest{960000};
  // The names of one page.
  size_t page = 64;
};

class Walk {
 public:
  // Removes the tables of the places that have no owner, and answers once each has been settled: a
  // Collector's collect().
  using Collect = std::function<void(std::vector<Place> places, Executor executor, Done<Outcome<>> done)>;

  // `kept`, `registers`, `collect` and `schedule` outlive this. `page` is not 0.
  Walk(KeptNames& kept, Registers& registers, Collect collect, dannan::contract::Schedule schedule, Executor strand, Walking settings,
       dannan::status::ScopedLogger log);
  Walk(const Walk&) = delete;
  Walk& operator=(const Walk&) = delete;

  // Walks from the first name. Asked while a walk is under way, another follows it.
  void begin();
  // Answers once no call is under way.
  void stop(Executor executor, Done<Outcome<>> done);

 private:
  void on_strand(std::function<void()> task);
  void later(std::chrono::milliseconds after, std::function<void()> task);
  // `next` as a callback: nothing once this has gone.
  template <typename Value>
  Done<Value> then(std::function<void(Value)> next);

  // Begins a step of calls made together, each counted by asking() and answered(); `next` follows once
  // all have answered, unless one failed or this was stopped. The caller ends with answered(none).
  void step(std::function<void()> next);
  void asking() { ++_open; }
  void answered(dannan::contract::Fault fault);

  void next_page();
  void read_tables();
  void read_leases();
  void end_leases();
  void drop_owners();
  void collect();
  void page_done();
  void again();
  void check_stopped();

  KeptNames& _kept;
  Registers& _registers;
  const Collect _collect;
  const dannan::contract::Schedule _schedule;
  const Executor _strand;
  const Walking _settings;
  const dannan::status::ScopedLogger _log;

  // All on the strand.
  bool _walking = false;
  bool _once_more = false;
  bool _stopped = false;
  // Whether a step has calls out, or the collector has the page.
  bool _calling = false;
  size_t _open = 0;
  bool _failed = false;
  std::function<void()> _next;
  std::chrono::milliseconds _wait;
  data::Bytes _after;
  // The page in hand: what the store gave, the leases of each table's owners, and the leases now timed.
  KeptNames::Page _page;
  std::map<Place, std::set<LeaseId>> _owners;
  std::map<LeaseId, uint64_t> _timed;
  // What this walk found of the leases it met: one for each mount.
  std::set<LeaseId> _live;
  std::set<LeaseId> _ended;
  std::function<void()> _on_stopped;
  // Held weakly by every task, which does nothing once this has gone.
  std::shared_ptr<int> _alive = std::make_shared<int>(0);
};

}  // namespace ath::lock
