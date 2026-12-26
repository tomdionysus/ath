//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

// A client's connection without a network: each server is a function that serves a request. A test says
// which servers are up, drops the connection, and loses requests or answers on the way. And a volume's
// capabilities in memory.

#include <boost/asio/post.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ath/client/capabilities.h"
#include "ath/client/connection.h"
#include "ath/client/requests.h"
#include "ath/meta/ports.h"
#include "dannan/contract/time_source.h"

namespace ath::test {

class ConnectionFake final : public client::Connection {
 public:
  struct Server {
    std::function<void(const client::Request&, client::Requests::Send)> serve;
    bool up = true;
    // The founding it welcomes a client into.
    std::string founding = "f1";
  };
  struct Sent {
    size_t server = 0;
    client::Request request;
    // How many sent before it had no answer yet.
    size_t unanswered = 0;
  };
  struct Tried {
    size_t server = 0;
    dannan::contract::TimePoint at;
  };

  // `time` outlives this.
  explicit ConnectionFake(const dannan::contract::TimeSource& time) : _time(time) {}

  size_t servers() const override { return nodes.size(); }

  void connect(size_t server, const client::SessionToken& token, Deadline, Executor executor, Done<Outcome<std::string>> done,
               std::function<void()> lost) override {
    using Answer = Outcome<std::string>;
    _lost = nullptr;
    drop();
    tried.push_back({server, _time.now()});
    tokens.push_back(token);
    const bool up = nodes.at(server).up;
    if (up) {
      _server = server;
      _lost = [executor, lost = std::move(lost)] { boost::asio::post(executor, lost); };
    }
    dannan::contract::answer_now<Answer>(executor, std::move(done),
                                         up ? Answer::success(nodes.at(server).founding) : Answer::failure(dannan::contract::Fault::unavailable, "no store node there"));
  }

  void send(const client::Request& request, Executor executor, Done<Outcome<client::Response>> done) override {
    if (!_server) return answer(executor, std::move(done), unreached());
    sent.push_back({*_server, request, _waiting.size()});
    const uint64_t id = ++_sent;
    _waiting.emplace(id, Waiting{std::move(executor), std::move(done)});
    if (drops_all) return drop();
    if (lose_requests) return;
    const bool loses = loses_answer && loses_answer(request);
    nodes.at(*_server).serve(request, [this, id, loses](const client::Response& response) {
      const auto at = _waiting.find(id);
      if (at == _waiting.end() || lose_answers || loses) return;
      Waiting waiting = std::move(at->second);
      _waiting.erase(at);
      answer(waiting.executor, std::move(waiting.done), Outcome<client::Response>::success(response));
    });
  }

  // The connection is lost, with every answer not yet delivered.
  void drop() {
    _server.reset();
    for (auto& [id, waiting] : std::exchange(_waiting, {})) answer(waiting.executor, std::move(waiting.done), unreached());
    if (_lost) std::exchange(_lost, nullptr)();
  }
  std::optional<size_t> server() const { return _server; }

  template <typename Kind>
  std::vector<Sent> sent_of() const {
    std::vector<Sent> out;
    for (const Sent& one : sent) {
      if (std::holds_alternative<Kind>(one.request.operation)) out.push_back(one);
    }
    return out;
  }

  std::vector<Server> nodes;
  // While set, a request never arrives; an answer never does; or the connection is lost at each request.
  bool lose_requests = false;
  bool lose_answers = false;
  bool drops_all = false;
  // Says of which requests alone the answer never arrives.
  std::function<bool(const client::Request&)> loses_answer;

  std::vector<Sent> sent;
  std::vector<Tried> tried;
  std::vector<client::SessionToken> tokens;

 private:
  struct Waiting {
    Executor executor;
    Done<Outcome<client::Response>> done;
  };
  static Outcome<client::Response> unreached() { return Outcome<client::Response>::failure(dannan::contract::Fault::unavailable, "the connection is lost"); }
  static void answer(const Executor& executor, Done<Outcome<client::Response>> done, Outcome<client::Response> value) {
    boost::asio::post(executor, [done = std::move(done), value = std::move(value)]() mutable { done(std::move(value)); });
  }

  const dannan::contract::TimeSource& _time;
  std::optional<size_t> _server;
  // Tells whoever connected that the connection is lost.
  std::function<void()> _lost;
  uint64_t _sent = 0;
  std::map<uint64_t, Waiting> _waiting;
};

// The capabilities in a map a test may alter, as a node that holds no key may.
class CapabilityStoreFake final : public client::CapabilityStore {
 public:
  void issue(client::IssuedCapability issued, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    const bool made = held.emplace(issued.terms.id, issued).second;
    answer<Nothing>(executor, std::move(done), {made ? meta::Error::none : meta::Error::exists, {}});
  }
  void revoke(client::CapabilityId id, Deadline, Executor executor, meta::Answer<Nothing> done) override {
    const auto at = held.find(id);
    if (at != held.end()) at->second.revoked = true;
    answer<Nothing>(executor, std::move(done), {at != held.end() ? meta::Error::none : meta::Error::no_entry, {}});
  }
  void find(client::CapabilityId id, Deadline, Executor executor, meta::Answer<client::IssuedCapability> done) override {
    ++finds;
    const auto at = held.find(id);
    if (at == held.end()) return answer<client::IssuedCapability>(executor, std::move(done), {meta::Error::no_entry, {}});
    answer<client::IssuedCapability>(executor, std::move(done), {meta::Error::none, at->second});
  }

  std::map<client::CapabilityId, client::IssuedCapability> held;
  bool down = false;
  size_t finds = 0;

 private:
  template <typename T>
  void answer(const Executor& executor, meta::Answer<T> done, meta::Reply<T> reply) {
    using Answered = dannan::contract::Outcome<meta::Reply<T>>;
    dannan::contract::answer_now<Answered>(executor, std::move(done),
                                           down ? Answered::failure(dannan::contract::Fault::unavailable, "no store") : Answered::success(std::move(reply)));
  }
};

}  // namespace ath::test
