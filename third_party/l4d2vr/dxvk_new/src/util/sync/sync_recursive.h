#pragma once

#include <atomic>

#include "../com/com_include.h"
#include "../thread.h"
#include "../util_likely.h"

namespace dxvk::sync {

  /**
   * \brief Recursive spinlock
   * 
   * Implements a spinlock that can be acquired
   * by the same thread multiple times.
   */
  class RecursiveSpinlock {

  public:

    void lock() {
      if (likely(BiasedLock()))
        return;
      LockSlow();
    }

    void unlock() {
      // m_bias cannot move on while this thread is inside.
      Bias& b = m_bias[m_biasCur.load(std::memory_order_relaxed)];
      if (b.tid.load(std::memory_order_relaxed) == dxvk::this_thread::get_id()) {
        const uint32_t depth = b.depth.load(std::memory_order_relaxed);
        if (depth) {
          b.depth.store(depth - 1, std::memory_order_release);
          return;
        }
      }
      UnlockSlow();
    }

    bool try_lock();

    // BMVR: reserve the lock for the calling thread (its lock/unlock become plain stores), or end that.
    // Holders are: the owner of m_owner, or the reserving thread with depth > 0. Any other thread takes
    // m_owner first, then raises m_revoke, makes every core see it (FlushProcessWriteBuffers) and waits for
    // depth 0, so the reserving thread needs no fence of its own. A reservation taken over from another thread
    // moves to a new slot, so a late write of the old thread cannot touch it; after the last slot: no more.
    void SetBias(bool on);

    // Locks taken by other threads since the last call (each one costs a FlushProcessWriteBuffers).
    uint32_t TakeForeignCount() { return m_foreign.exchange(0, std::memory_order_relaxed); }

    // This many locks by other threads since the last TakeForeignCount end the reservation.
    static constexpr uint32_t MaxForeign = 64;

    // BMVR lock profiling: current owner thread id (0 = free).
    uint32_t owner() const { return m_owner.load(std::memory_order_relaxed); }

  private:

    struct Bias {
      std::atomic<uint32_t> tid   = { 0u };
      std::atomic<uint32_t> depth = { 0u };
    };
    static constexpr uint32_t BiasSlots = 1024;

    bool BiasedLock() {
      const uint32_t cur = m_biasCur.load(std::memory_order_acquire);
      Bias& b = m_bias[cur];
      if (b.tid.load(std::memory_order_relaxed) != dxvk::this_thread::get_id())
        return false;
      const uint32_t depth = b.depth.load(std::memory_order_relaxed);
      b.depth.store(depth + 1, std::memory_order_relaxed);
      if (depth)
        return true;
      std::atomic_signal_fence(std::memory_order_seq_cst);
      // Order matters: the slot moves on before m_revoke is lowered.
      if (likely(m_revoke.load(std::memory_order_acquire) == 0
              && m_biasCur.load(std::memory_order_acquire) == cur))
        return true;
      b.depth.store(0, std::memory_order_release);
      return false;
    }

    void LockSlow();
    void UnlockSlow();
    bool TryLockSlow();
    void Revoke();

    Bias                  m_bias[BiasSlots];
    std::atomic<uint32_t> m_biasCur   = { 0u };
    std::atomic<uint32_t> m_revoke    = { 0u };
    std::atomic<uint32_t> m_foreign   = { 0u };

    std::atomic<uint32_t> m_owner   = { 0u };
    uint32_t              m_counter = { 0u };
    
  };

}
