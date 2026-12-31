#include "egalis/raft/session.hpp"
#include <cstdlib>
#include <new>
using namespace egalis::raft;
// Trigger only the large read during application, after the cache node exists.
static bool armed = false;
void* operator new(std::size_t size) {
  if (armed && size >= 4096) { armed = false; throw std::bad_alloc(); }
  if (auto p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
int main() {
  Group g{1};
  Node n{1};
  SessionApplication app(g, n);
  app.consume(g, n, Index{1}, {1, 1, OpenSession{}});
  app.consume(g, n, Index{2}, {1, 1, Operation{1, egalis::kv::Put{"k", std::string(4096, 'x')}}});
  SessionRequest read{1, 1, Operation{2, egalis::kv::Get{"k"}}};
  armed = true;
  try { app.consume(g, n, Index{3}, read); return 2; }
  catch(const std::bad_alloc&) {}
  try { app.consume(g, n, Index{3}, read); return 3; }
  catch(const std::logic_error&) {}
  try { (void)app.read("k"); return 4; }
  catch(const std::logic_error&) {}
  return 0;
}
