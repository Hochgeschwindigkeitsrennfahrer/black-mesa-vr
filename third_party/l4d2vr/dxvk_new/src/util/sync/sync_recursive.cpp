#include "sync_recursive.h"
#include "sync_spinlock.h"

namespace dxvk::sync {

  void RecursiveSpinlock::LockSlow() {
    spin(2000, [this] { return TryLockSlow(); });
    Revoke();
  }


  void RecursiveSpinlock::UnlockSlow() {
    if (likely(m_counter == 0)) {
      if (m_revoke.load(std::memory_order_relaxed))
        m_revoke.store(0, std::memory_order_release);
      m_owner.store(0, std::memory_order_release);
    } else {
      m_counter -= 1;
    }
  }


  bool RecursiveSpinlock::try_lock() {
    if (BiasedLock())
      return true;
    if (!TryLockSlow())
      return false;
    Revoke();
    return true;
  }


  // The caller owns m_owner. Wait until the reserving thread is outside.
  void RecursiveSpinlock::Revoke() {
    if (m_revoke.load(std::memory_order_relaxed))
      return;
    Bias& b = m_bias[m_biasCur.load(std::memory_order_relaxed)];
    const uint32_t bias = b.tid.load(std::memory_order_relaxed);
    if (likely(bias == 0 || bias == dxvk::this_thread::get_id()))
      return;
    m_revoke.store(1, std::memory_order_seq_cst);
    FlushProcessWriteBuffers();
    spin(2000, [&b] { return b.depth.load(std::memory_order_acquire) == 0; });
    m_foreign.fetch_add(1, std::memory_order_relaxed);
  }


  void RecursiveSpinlock::SetBias(bool on) {
    const uint32_t tid = dxvk::this_thread::get_id();
    Bias& now = m_bias[m_biasCur.load(std::memory_order_acquire)];
    const uint32_t seen = now.tid.load(std::memory_order_relaxed);
    if (on == (seen == tid) || (!on && seen == 0))
      return;
    if (seen == tid && now.depth.load(std::memory_order_relaxed) != 0)
      return;
    LockSlow();   // any other reservation is revoked and outside from here on
    // Not while an outer call of this thread holds the lock: its unlock must match its lock.
    const uint32_t cur = m_biasCur.load(std::memory_order_relaxed);
    Bias& b = m_bias[cur];
    const uint32_t owner = b.tid.load(std::memory_order_relaxed);
    if (m_counter == 0) {
      if (owner == 0 || owner == tid)
        b.tid.store(on ? tid : 0, std::memory_order_relaxed);
      else if (cur + 1 < BiasSlots) {
        m_bias[cur + 1].tid.store(on ? tid : 0, std::memory_order_relaxed);
        m_biasCur.store(cur + 1, std::memory_order_release);
      }
    }
    UnlockSlow();
  }


  bool RecursiveSpinlock::TryLockSlow() {
    uint32_t threadId = dxvk::this_thread::get_id();

    // BMVR: re-entry by the owner (nested d3d9 calls) without a locked
    // read-modify-write, and no cmpxchg while another thread holds it. Only
    // the owner thread ever stores its own id or touches m_counter.
    const uint32_t owner = m_owner.load(std::memory_order_relaxed);
    if (owner == threadId) {
      m_counter += 1;
      return true;
    }
    if (owner != 0)
      return false;

    uint32_t expected = 0;

    bool status = m_owner.compare_exchange_weak(
      expected, threadId, std::memory_order_acquire);
    
    if (status)
      return true;
    
    if (expected != threadId)
      return false;
    
    m_counter += 1;
    return true;
  }

}
