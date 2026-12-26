//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A client's session, whichever store node it is on (design 4.2, decisions 89 and 90). It gives each
// request its number and slot, renews the session, and when the connection is lost connects again. A
// store node that still has the session is sent what was under way again, under the same numbers, so
// each change is made once. On any other the session begins anew: the node is told what the client has
// seen, then given back the client's holds and locks, and only then asked anything else. There a change
// whose answer was lost is not sent again, being answered timed_out, but for a write, which goes with
// the clock the client had seen when it was first sent.
//
// A store node may welcome the client into another founding of the volume's cluster than the one its
// session was last begun in (decision 109). Nothing the client had from the earlier one stands there: the
// session begins with nothing seen, gives back no hold and no lock, and answers io for whatever names an
// inode by a proof of the earlier founding.
//
// It keeps what a move needs, the holds and each lock holder's ranges and lease, from the answers that
// pass through it.
//
// Thread safety: every member may be called from any thread; the state is the strand's alone. Answers
// are posted to the executor given. The owner destroys this only after stop() has answered and the
// strand's executor has stopped running; the connection is the owner's to close.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/connection.h"
#include "ath/client/message.h"
#include "ath/lock/table.h"
#include "dannan/contract/completion.h"
#include "dannan/contract/time_source.h"

namespace ath::client {

class RemoteSession {
 public:
  using Deadline = dannan::contract::Deadline;
  using Executor = dannan::contract::Executor;
  using TimePoint = dannan::contract::TimePoint;
  template <typename T>
  using Done = dannan::contract::Done<T>;
  template <typename T>
  using Outcome = dannan::contract::Outcome<T>;
  // Each call a fresh 64-bit draw, for the jitter of the waits.
  using Draw = std::function<uint64_t()>;
  // Names one request to interrupt(); never used twice.
  using Ticket = uint64_t;

  struct Limits {
    // Requests under way at once, beside the session's own: fewer than slots_max by four.
    uint32_t slots = 256;
    // Of those, how many no wait for a lock may use, so that the unlock it waits for can be sent.
    uint32_t kept = 32;
    // Requests waiting for a slot: this many waits for locks, and this many others.
    size_t queue = 4096;
  };
  struct Timing {
    // The period of the store node's lease on the client's locks (lock::RegisterLocks).
    std::chrono::milliseconds period{30'000};
    // How long after one Renew was answered the next is sent.
    std::chrono::milliseconds renew{10'000};
    // How long a store node is given to connect, and for each of the session's own requests.
    std::chrono::milliseconds call{5'000};
    // How long one of those may go unanswered before the connection counts as lost.
    std::chrono::milliseconds silent{8'000};
    // The wait after every server was tried once, doubled after each further round up to the longest.
    std::chrono::milliseconds first_wait{100};
    std::chrono::milliseconds longest_wait{10'000};
  };

  // An answer. A fault is the store node's, or this session's: timed_out past the deadline, or for a
  // change whose answer was lost at a move, which may have been made; cancelled once interrupted or
  // stopped; failed for a holder whose locks were lost at a move. The error `again` is also this
  // session's, for a request past the queue's bound, and `io`, for an append asked again that another
  // store node may have laid (M.36): this one could not tell that it is the same.
  struct Answer {
    Response response;
    // For a Write sent again to another store node: the clock the client had seen when it was first
    // sent, which a repeat of it is to carry.
    std::optional<HeadClock> first_sent;
    // This session answered, timed_out or cancelled, a request that a store node may have carried out or
    // may carry out yet.
    bool in_doubt = false;
  };
  // What became of a request answered in doubt, told once when nothing can come of it any more: its store
  // node's late answer, or none when no answer to it can come.
  using Over = Done<std::optional<Response>>;
  // Proofs, and how many foundings the session had left when they were given: none until founded() says.
  struct Proven {
    std::vector<Proof> proofs;
    uint64_t founding = 0;
  };
  // Told that the session has begun in another founding: with Begin's answer there, the client's root and
  // its proof, and what Proven::founding is for the proofs given from now on.
  using Founded = std::function<void(const Response& begun, uint64_t founding)>;

  // `strand` runs one task at a time. `token` is drawn at random for this session.
  RemoteSession(Connection& connection, SessionToken token, const dannan::contract::TimeSource& time, dannan::contract::Schedule schedule, Draw draw,
                Limits limits, Timing timing, Executor strand);
  RemoteSession(const RemoteSession&) = delete;
  RemoteSession& operator=(const RemoteSession&) = delete;

  // Begins the session, trying each server until one answers. Answers with Begin's answer, the client's
  // root and its proof or why the client is refused, or with timed_out; it goes on trying until stop.
  // Once.
  void start(Deadline deadline, Executor executor, Done<Response> done);

  // Calls `founded` on the strand at each later founding, before anything is asked in it; and once now if
  // the session has left a founding already. Whatever `founded` reads outlives this. Once.
  void watch(Founded founded);

  // Asks `operation`, with the proofs of the inodes it names, and answers once: by `deadline`, or with
  // none, which only a lock waited for for ever has, whenever it is granted or interrupted. Requests
  // asked while no store node serves the session wait for one. After an answer in doubt, and only then,
  // `over` is called, on the same executor. With proofs of an earlier founding it is not sent: what lets go
  // of something is answered as made, there being nothing of it left, and anything else with the error io.
  Ticket ask(Operation operation, Proven proven, std::optional<Deadline> deadline, Executor executor, Done<Answer> done, Over over = nullptr);

  // Ends the wait for ever of the lock asked under `ticket`, which is answered cancelled unless it was
  // granted first; or takes back any request not sent yet. Nothing for one that was answered.
  void interrupt(Ticket ticket);

  // Refuses what is asked from now on, answers all that is not yet answered cancelled, and ends the
  // session on its store node. Answers when that did; or with a fault at the deadline, or when no store
  // node is connected, which then ends the session once it finds the client gone. Once.
  void stop(Deadline deadline, Executor executor, Done<Outcome<dannan::contract::Nothing>> done);

 private:
  // Where the session stands: `serving` alone sends the client's requests.
  enum class State : uint8_t { idle, connecting, probing, beginning, restoring, serving, waiting, stopping, stopped };
  // What becomes of a request under way when the session moves.
  enum class AtMove : uint8_t { again, again_with_clock, lost };
  // Says which, each kind named, so that a new one does not compile until it is sorted.
  struct Sorting;
  // The slots of the session's own requests, one at a time in each, so that none is refused because
  // another runs: Begin; Hold and TakeOver; Renew; End. Begin has its own because it may be tried on
  // another store node while this one still has the session, and one of the others under way.
  enum Own : uint32_t { beginning = 0, settling = 1, renewing = 2, ending = 3 };
  static constexpr uint32_t own_slots = 4;

  struct Call {
    Ticket ticket = 0;
    // As it was last sent. Its number is 0 while it is not under way.
    Request request;
    // Proven::founding of its proofs.
    uint64_t founding = 0;
    std::optional<TimePoint> due;
    Executor executor;
    Done<Answer> done;
    // Kept after an answer in doubt until it is told, and let go at any other.
    Over over;
    // Sent at least once, to this store node or an earlier one.
    bool sent = false;
    bool in_doubt = false;
    // Its caller has its answer, or never wanted one. Under way, it keeps its slot until the store node
    // answers it.
    bool answered = false;
    // Sent again as an InterruptLock of nothing, so that it is not made late.
    bool voided = false;
    bool interrupted = false;
    // The clock seen when it was first sent.
    std::optional<HeadClock> first_sent;
  };
  using CallPtr = std::shared_ptr<Call>;

  // One of the session's own requests that is not answered yet, and when it was first sent.
  struct OwnCall {
    Request request;
    TimePoint asked;
    std::function<void(const Response&, TimePoint asked)> done;
  };

  // An inode the client holds, as often as the store node counts it.
  struct Held {
    uint64_t count = 0;
    std::vector<Proof> proofs;
    // How many of them the store node of the session numbered so has.
    uint64_t session = 0;
    uint64_t restored = 0;
  };
  using HeldKey = std::pair<meta::Ino, meta::Generation>;
  // What one holder has at one place.
  struct Leased {
    uint32_t pid = 0;
    std::vector<Proof> proofs;
    ProvenLease under;
    lock::Ranges ranges;
    // The session whose store node's lease that is, and when it ends at the latest once that session
    // has gone.
    uint64_t session = 0;
    TimePoint until;
    // The number of the last lock granted, and what unlocks sent after it were giving up when a move left
    // them unanswered, their callers having been told timed_out. They are not sent again: nothing else
    // would say that the holder does not miss those bytes.
    uint64_t taken = 0;
    std::vector<std::pair<uint64_t, uint64_t>> given_up;
    // Lost at a move: the holder is told so until it is forgotten.
    bool lost = false;
  };
  using LeasedKey = std::pair<lock::Place, lock::Holder>;
  // An append that was sent and whose caller was not told what became of it.
  struct Undecided {
    uint64_t sequence = 0;
    // The session it was sent in: its store node alone knows a repeat of it.
    uint64_t session = 0;
    // Sent more than once: a refusal of the last asking says nothing of those before it.
    bool repeated = false;
  };

  // Runs `task` on the strand, now or after `after`, unless this has gone.
  void on_strand(std::function<void()> task);
  void later(std::chrono::milliseconds after, std::function<void()> task);

  // Getting to a store node that serves the session.
  void connect();
  void connected(const std::string& founding);
  // The server tried did not take the session: the next one, after a wait once all were tried.
  void next_server();
  void back_off();
  // The connection there was is lost, or silent.
  void lose_connection();
  void probe();
  // The store node connected to no longer has the session.
  void forgotten();
  void begin();
  void begun(const Response& response, TimePoint asked);
  void refused(const Response& why);
  // Whether the store node connected to is of another founding than the last session begun.
  bool another_founding() const { return _session != 0 && _joining != _founding; }
  // Forgets what the client had from the last founding, and answers every request with a proof of it.
  void leave_founding();
  // Answers a request whose proofs are of an earlier founding.
  void leave_behind(const CallPtr& call);
  // The session is new on its store node: sorts what was under way on the last one.
  void move_calls();
  // Gives the store node the next hold or lock it does not have, and serves once there is none.
  void restore();
  void restore_later();
  void restore_hold(const HeldKey& key);
  void restore_lease(const LeasedKey& key);
  void lose_lease(const LeasedKey& key);
  void resend();
  void renew_later();
  void renewed(const Response& response, TimePoint asked);
  void ended(Outcome<dannan::contract::Nothing> got);

  void own(Own slot, Operation operation, std::vector<Proof> proofs, std::function<void(const Response&, TimePoint)> done);
  void send_own(Own slot);

  // The client's requests.
  void admit(const CallPtr& call);
  void pump();
  void send(const CallPtr& call);
  void transmit(const CallPtr& call);
  void settle(const CallPtr& call, const Response& response);
  // Keeps what `response` says the client has now.
  void record(const Call& call, const Response& response);
  // The answer of a request by a holder whose locks were lost, or none when it is to be sent.
  std::optional<Response> told_lost(const Operation& operation);
  // Whether it is an append that an earlier session's store node may have laid.
  bool may_be_laid(const Operation& operation) const;
  // Forgets the append once its caller is told by `response` whether it was laid.
  void decide(const Append& append, const Response& response);
  void answer(const CallPtr& call, Response response);
  // Answers with this session's own fault, in doubt if the request was ever sent.
  void fail(const CallPtr& call, Fault fault);
  // Tells one that was answered in doubt what it came to.
  void end_doubt(const CallPtr& call, std::optional<Response> late);
  void unqueue(const CallPtr& call);
  void end_wait(uint64_t number);
  void see(const HeadClock& clock);
  static bool waits(const Call& call);

  Connection& _connection;
  const SessionToken _token;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::Schedule _schedule;
  const Draw _draw;
  const Limits _limits;
  const Timing _timing;
  const Executor _strand;
  // Goes with this, so that a task booked for later finds nothing to run on.
  const std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
  std::atomic<Ticket> _tickets{0};

  State _state = State::idle;
  // Counts connections, so that what an earlier one still answers is told apart.
  uint64_t _connections = 0;
  // Counts sessions begun, 0 for none yet, and the server that has the last, unless it was forgotten.
  uint64_t _session = 0;
  std::optional<size_t> _home;
  size_t _server = 0;
  // The founding the last session was begun in, the one the store node connected to is of, and how many
  // the session has left.
  std::string _founding;
  std::string _joining;
  uint64_t _foundings = 0;
  Founded _founded;
  // Begin's answer in this founding, for a watch() that comes after it; none in the first.
  std::optional<Response> _refounded;
  // Servers tried in this round, and rounds waited after.
  size_t _tried = 0;
  uint32_t _rounds = 0;
  // Whether a lost connection is made again at once. Not twice, until a Renew sent by the timer was
  // answered in between, or a server that accepts and then drops would be asked in a spin.
  bool _at_once = true;
  uint64_t _number = 0;
  std::array<std::optional<OwnCall>, own_slots> _own;
  // When the last Renew or Begin that was answered was asked: the lease stands for a period from then.
  std::optional<TimePoint> _renewed;
  HeadClock _seen;

  // By slot. The slots below `_next_slot` that are not here are in `_free`.
  std::map<uint32_t, CallPtr> _under_way;
  std::set<uint32_t> _free;
  uint32_t _next_slot = own_slots;
  size_t _waits_under_way = 0;
  std::deque<CallPtr> _waits;
  std::deque<CallPtr> _others;
  // Those whose callers have no answer yet.
  std::map<Ticket, CallPtr> _calls;
  std::map<HeldKey, Held> _holds;
  std::map<LeasedKey, Leased> _leases;
  // The last append of each file, until its caller knows, or the file is let go.
  std::map<HeldKey, Undecided> _undecided;

  std::function<void(Response)> _started;
  std::function<void(Outcome<dannan::contract::Nothing>)> _stopped;
};

}  // namespace ath::client
