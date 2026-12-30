#include "egalis/raft/loopback.hpp"
#include <charconv>
#include <iomanip>
#include <iostream>

namespace {
using namespace egalis;
using namespace egalis::raft;

template<class T = std::uint64_t>
T number(std::string_view s) {
  T n{};
  const auto end = s.data() + s.size();
  auto [ptr, error] = std::from_chars(s.data(), end, n);
  if (ptr != end || error != std::errc{} || !n) throw std::invalid_argument("invalid positive integer");
  return n;
}

kv::Command command(int argc, char** argv) {
  std::string_view verb = argv[7];
  if (verb == "GET" && argc == 9) return kv::Get{argv[8]};
  if (verb == "PUT" && argc == 10) return kv::Put{argv[8], argv[9]};
  if (verb == "CAS" && argc == 11)
    return kv::CompareAndSwap{argv[8], argv[9], argv[10]};
  if (verb == "CAS-ABSENT" && argc == 10)
    return kv::CompareAndSwap{argv[8], std::nullopt, argv[9]};
  throw std::invalid_argument("expected GET key, PUT key value, CAS key expected desired, CAS-ABSENT key desired");
}

void value(const std::optional<std::string>& text) {
  if (text) std::cout << std::quoted(*text);
  else std::cout << "absent";
}

int run(int argc, char** argv) {
  if (argc < 6) throw std::invalid_argument("expected group count base-port mode args...");
  const unsigned count = number<unsigned>(argv[2]), base = number<unsigned>(argv[3]);
  const bool split = std::string_view(argv[1]) == "split";
  auto cluster = [&] { return loopback::Cluster{Group{number(argv[1])}, count, base}; };
  auto pair = [&] { return loopback::Split{count, base}; };
  const std::string_view mode = argv[4];
  if ((mode == "create" || mode == "recover") && argc == 7) {
    Node self{number(argv[5])};
    auto open = mode == "create" ? Open::create : Open::recover;
    if (split) loopback::serve(pair(), self, argv[6], open);
    else loopback::serve(cluster(), self, argv[6], open);
    return 0;
  }
  if (mode == "status" && argc == (split ? 7 : 6)) {
    auto c = split ? pair().cluster(Group{number(argv[6])}) : cluster();
    auto s = loopback::status(c, Node{number(argv[5])});
    if (!s) return 2;
    std::cout << (s->leader ? "leader" : "other") << " applied " << s->applied.value() << '\n';
    return 0;
  }
  if (mode != "call" || argc < 9) throw std::invalid_argument("invalid mode or arguments (transactions, membership changes and migration unsupported)");
  Request req{number(argv[5]), number(argv[6]), command(argc, argv)};
  auto response = split ? loopback::call(pair(), req, std::chrono::seconds(5))
                        : loopback::call(cluster(), req, std::chrono::seconds(5));
  if (!response) {
    std::cout << "unknown\n";
    return 2;
  }
  if (!response->result) {
    std::cout << "identity conflict\n";
    return 3;
  }
  if (auto get = std::get_if<kv::GetResult>(&*response->result)) value(get->value);
  else if (auto cas = std::get_if<kv::CasResult>(&*response->result)) {
    std::cout << (cas->exchanged ? "exchanged " : "unchanged ");
    value(cas->observed);
  } else std::cout << "ok";
  std::cout << '\n';
  return 0;
}
}

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
