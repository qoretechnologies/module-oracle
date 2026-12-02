/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
  AQNotifyRegistry.h

  Qore Programming Language

  Copyright (C) 2026 Qore Technologies, s.r.o.

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
*/

#ifndef _QORE_ORACLE_AQNOTIFYREGISTRY_H
#define _QORE_ORACLE_AQNOTIFYREGISTRY_H

// no dependencies, so that test/aq-notify-registry.cpp can test it without Qore or an Oracle client

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <new>

#ifndef DLLLOCAL
#define DLLLOCAL
#endif

//! the active AQ subscriptions, by the token that the Oracle client passes to their notification callback
/** The Oracle client calls the notification callback of a subscription on its notification thread with the context
    that was given when the subscription was registered, and it can do so while another thread unregisters the
    subscription and frees the queue, its dequeue object and its connection (stopSubscription(), the queue's
    destructor, or the watchdog restoring a lost subscription on a new connection).  The context is therefore a token
    (the subscription's identifier), never a pointer: the callback finds the queue here, under the registry's lock, and
    takes what it needs (references) before the lock is released, and a subscription is removed from the registry
    before its queue can be freed, so a late or concurrent notification finds nothing and is dropped (qore#7031).

    Lock order: the queue's own lock, if held, then the registry's lock, then the locks that the function given to
    with() takes; the function must not call add() or remove(), and takes no lock of the Qore library (see the fork
    handlers below).
*/
template <typename T>
class AQNotifyRegistry {
public:
    DLLLOCAL AQNotifyRegistry() {
    }

    AQNotifyRegistry(const AQNotifyRegistry&) = delete;
    AQNotifyRegistry& operator=(const AQNotifyRegistry&) = delete;

    //! registers the queue for the token, which must not be 0 (no subscription has it)
    /** @return 0 if registered, -1 if there was no memory for the entry (then nothing was registered)
    */
    DLLLOCAL int add(uintptr_t token, T* queue) {
        assert(token);
        assert(queue);
        std::lock_guard<std::mutex> l(m);
        try {
            subscriptions[token] = queue;
        } catch (std::bad_alloc&) {
            return -1;
        }
        return 0;
    }

    //! removes the token's entry, if any; a notification that looks the token up afterwards finds nothing
    /** Waits for a function that with() is running for any token, so that once it returns, no function runs for the
        removed queue
    */
    DLLLOCAL void remove(uintptr_t token) {
        if (!token) {
            return;
        }
        std::lock_guard<std::mutex> l(m);
        subscriptions.erase(token);
    }

    //! calls the function with the token's queue under the registry's lock, if the token is registered
    /** @return true if the token was registered and the function was called
    */
    template <typename F>
    DLLLOCAL bool with(uintptr_t token, F&& f) {
        if (!token) {
            return false;
        }
        std::lock_guard<std::mutex> l(m);
        typename map_t::iterator i = subscriptions.find(token);
        if (i == subscriptions.end()) {
            return false;
        }
        f(i->second);
        return true;
    }

    //! returns true if the token is registered
    DLLLOCAL bool contains(uintptr_t token) const {
        std::lock_guard<std::mutex> l(m);
        return subscriptions.find(token) != subscriptions.end();
    }

    //! returns the number of registered subscriptions
    DLLLOCAL size_t size() const {
        std::lock_guard<std::mutex> l(m);
        return subscriptions.size();
    }

    //! the fork handlers of the registry's lock (see QoreForkHandler.h): the lock is acquired before fork(), so that
    //! no other thread holds it when the process is copied, and released afterwards by the forking thread, which
    //! holds it, in the parent and in the child
    /** The entries of the parent's subscriptions stay in the child, which neither notifies nor ends them (nothing is
        freed in the child's handler)
    */
    DLLLOCAL static void forkPrepare(void* arg) {
        static_cast<AQNotifyRegistry*>(arg)->m.lock();
    }

    DLLLOCAL static void forkParent(void* arg) {
        static_cast<AQNotifyRegistry*>(arg)->m.unlock();
    }

    DLLLOCAL static void forkChild(void* arg) {
        static_cast<AQNotifyRegistry*>(arg)->m.unlock();
    }

private:
    typedef std::map<uintptr_t, T*> map_t;

    mutable std::mutex m;
    map_t subscriptions;
};

#endif
