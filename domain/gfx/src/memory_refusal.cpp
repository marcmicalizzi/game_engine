#include <domain/gfx/memory_refusal.h>

namespace engine::gfx {

namespace {
thread_local MemoryRefusalScope* t_refusal = nullptr;
}  // namespace

MemoryRefusalScope::MemoryRefusalScope(u32 refuse) noexcept : outer_(t_refusal), refuse_(refuse) {
  t_refusal = this;
}

MemoryRefusalScope::~MemoryRefusalScope() { t_refusal = outer_; }

bool detail::memory_refused(const MemoryAsk& ask) {
  MemoryRefusalScope* scope = t_refusal;
  if (scope == nullptr) return false;
  const u32 index = static_cast<u32>(scope->asks_.size());
  scope->asks_.push_back(ask);
  if (index != scope->refuse_) return false;
  scope->refused_ = true;
  return true;
}

}  // namespace engine::gfx
