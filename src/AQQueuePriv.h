/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
  AQQueuePriv.h

  Qore Programming Language

  Copyright (C) 2003 - 2026 Qore Technologies, sro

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

#ifndef AQQUEUEPRIV_H
#define AQQUEUEPRIV_H

#include <qore/Qore.h>
#include "oracle.h"
#include "ocilib_internal.h"
#include "AQNotifyRegistry.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include <unistd.h>

class AQMessagePriv;

DLLLOCAL extern qore_classid_t CID_AQQUEUE;
DLLLOCAL extern QoreClass* QC_AQQUEUE;

class AQQueuePriv : public AbstractPrivateData {
protected:
   DLLLOCAL virtual ~AQQueuePriv();

public:
   DLLLOCAL AQQueuePriv(Datasource *ds, const QoreStringNode* tname, const QoreStringNode* qname, ExceptionSink *xsink);
   DLLLOCAL void destructor(ExceptionSink* xsink);

   DLLLOCAL void connect(ExceptionSink *xsink);
   DLLLOCAL void disconnect(ExceptionSink *xsink);

   DLLLOCAL OCI_TypeInfo* typeInfo() { return m_typeInfo; }
   DLLLOCAL QoreOracleConnection* connection() { return m_conn; }
   DLLLOCAL DateTimeNode *getDate(OCIDate* handle) { return m_conn->getDate(handle); }

   DLLLOCAL bool commit(ExceptionSink *xsink);
   DLLLOCAL bool rollback(ExceptionSink *xsink);

   DLLLOCAL bool post(AQMessagePriv *message, ExceptionSink *xsink);
   DLLLOCAL bool post(const QoreHashNode *h, ExceptionSink *xsink);

   DLLLOCAL QoreObject* getMessage(QoreObject* self, int timeout, ExceptionSink *xsink);

   DLLLOCAL void startSubscription(QoreObject *qo, unsigned port, int64 timeout, ExceptionSink *xsink);

   // returns -1 if an exception was raised, 0 if not: note: no error is raised if there is no active subscription
   DLLLOCAL int stopSubscription(ExceptionSink *xsink);

   DLLLOCAL QoreObject* qoreObject() { return m_self; }

   //! Returns the sandbox of the code that started the current subscription, or nullptr if none was started
   /** The subscription's callbacks are called on threads that Qore did not start (the OCI notification thread
       and the subscription watchdog thread) and must run under this sandbox.
   */
   DLLLOCAL std::shared_ptr<const QoreSandboxCapture> getSandbox() const;

   //! Called by the subscription watchdog thread: restores a subscription whose connection was lost
   /** Runs under the sandbox of the code that started the subscription; if the subscription cannot be restored,
       the object is removed from the watchdog and the loss is reported with notifySubscriptionLost() on the notifier
       thread.
   */
#ifdef DEBUG
   /** @param dbg_requested true if the check belongs to a round of the watchdog that the tests requested (see
       AQSubscriptionManager::dbgCheckNow()): only such a check honors a loss forced with dbgForceLost()
   */
   DLLLOCAL void checkSubscription(bool dbg_requested);
#else
   DLLLOCAL void checkSubscription();
#endif

   //! Calls AQQueue::onSubscriptionLost() for the subscription that checkSubscription() could not restore
   /** Runs under the sandbox of the code that started the subscription, without the calling thread's session
       information (see OraThreadSessionInfoScope); no lock is held when onSubscriptionLost() is called, so it can
       restart the subscription.
   */
   DLLLOCAL void notifySubscriptionLost();

   //! the result of notify()
   enum class NotifyResult {
      //! no active subscription has the token (it was stopped, or its queue was freed): the notification is dropped
      Dropped,
      //! the notification was queued for the dispatch thread
      Queued,
      //! the callback was made on the calling thread, as the dispatch thread could not be started
      Made,
      //! the dispatcher has been stopped, as the module is being deleted: the notification is dropped
      Stopped,
   };

   //! Called by the Oracle client's notification thread for a notification of the subscription with the given token
   /** The token is the context that the subscription was registered with (see AQNotifyRegistry): the queue is found
       in the registry, and the references that the callback needs are taken under its lock, so that a notification
       that the client delivers while another thread stops the subscription or frees the queue never uses a queue,
       dequeue object or connection that has been freed (qore#7031).

       Queues the notification for the module's dispatch thread, which calls deliverAsyncMessage(): the notification
       thread holds a lock of the Oracle client while it runs, which the client also takes when a subscription is
       started or stopped, so it calls no %Qore code and takes no lock of the queue.  If the dispatch thread cannot be
       started, the callback is made on the calling thread, with no lock held.
   */
   DLLLOCAL static NotifyResult notify(uintptr_t token);

   //! Returns the token of the active subscription that the Oracle client passes to the notification callback, or 0
   //! if the queue has no active subscription
   DLLLOCAL uintptr_t subscriptionToken() const {
      std::lock_guard<std::mutex> sl(m_sandbox_lock);
      return static_cast<uintptr_t>(m_subscription);
   }

   //! Calls AQQueue::onAsyncMessage() on the given object for a notification of the given subscription
   /** Called on the module's dispatch thread with no lock held (or on the notification thread if the dispatch thread
       cannot be started); runs under the sandbox of the code that started the subscription, without the calling
       thread's session information (see OraThreadSessionInfoScope).  Nothing is called if the subscription was
       stopped after the notification was queued.
   */
   DLLLOCAL void deliverAsyncMessage(QoreObject* obj, uint64_t subscription);

#ifdef DEBUG
   //! Calls the code while the calling thread holds the queue's lock; DEBUG builds only
   /** Lets the tests hold the queue's lock while a notification of its subscription is delivered.
   */
   DLLLOCAL QoreValue dbgWithLock(const ResolvedCallReferenceNode* code, ExceptionSink* xsink);

   //! Makes a callback of the active subscription as for a notification or a lost subscription; DEBUG builds only
   /** Lets the tests make callbacks on the dispatch thread in a known order, with no notification from the server:
       with \a here false, the callback is queued for the dispatch thread as the Oracle client's notification thread
       and the watchdog queue it; with \a here true, it is made on the calling thread, as when the dispatch thread
       cannot be started.

       @param lost true for AQQueue::onSubscriptionLost(), false for AQQueue::onAsyncMessage()
       @param here true to make the callback on the calling thread
       @param xsink an exception is raised if there is no active subscription

       @return \c "queued", \c "failed" or \c "stopped" (see AQCallbackDispatcher::PostResult), or \c "made" if the
       callback was made on the calling thread
   */
   DLLLOCAL QoreValue dbgCallback(bool lost, bool here, ExceptionSink* xsink);

   //! Makes the next check of the watchdog in a requested round handle the subscription as lost and not restorable;
   //! DEBUG builds only
   /** The check (in a round requested with AQSubscriptionManager::dbgCheckNow()) stops the subscription as for a lost
       connection whose subscription cannot be registered again, and reports the loss with
       AQQueue::onSubscriptionLost() (see checkSubscription())

       @return 0 for OK, -1 if an exception was raised (the queue has no active subscription)
   */
   DLLLOCAL int dbgForceLost(ExceptionSink* xsink) {
      std::lock_guard<std::mutex> sl(m_sandbox_lock);
      if (!m_subscription) {
         xsink->raiseException("AQQUEUE-ERROR", "the queue has no active subscription");
         return -1;
      }
      m_dbg_lost.store(true);
      return 0;
   }

   //! Delivers a notification of the active subscription as the Oracle client's notification thread does; DEBUG
   //! builds only
   /** Must be called on a thread that %Qore did not start (see aq_dbg_notify()).
   */
   DLLLOCAL NotifyResult dbgNotify() {
      return notify(subscriptionToken());
   }

   //! Creates a queue without a connection whose subscription is registered for the notification callback with the
   //! given object, as if it had been started; DEBUG builds only
   /** Lets the tests deliver notifications through AQQueuePriv::notify() without a database (see
       dbg_aq_notify_at_exit()); the subscription is ended with dbgEndFakeSubscription(), and its callback, if made,
       calls AQQueue::onAsyncMessage() on the object.  No thread ID is reserved for it, and the watchdog does not
       check it.

       @return the queue (referenced), or nullptr if an exception was raised
   */
   DLLLOCAL static AQQueuePriv* dbgFakeSubscription(QoreObject* self, ExceptionSink* xsink);

   //! Ends a subscription that dbgFakeSubscription() registered; DEBUG builds only
   DLLLOCAL void dbgEndFakeSubscription() {
      clearSubscriptionUnlocked();
      // the capture is released without the lock (see startSubscription())
      std::shared_ptr<const QoreSandboxCapture> sandbox;
      std::lock_guard<std::mutex> sl(m_sandbox_lock);
      m_sandbox.swap(sandbox);
   }
#endif

   //! Returns true in a child process created with fork() after the object was created
   /** The queue's session and subscription belong to the parent: the child shares the session's network connection
       with the parent, and the threads that serve the subscription (the Oracle client's notification thread and the
       module's watchdog thread, which can hold the object's lock) exist only in the parent.
   */
   DLLLOCAL bool isForkedChild() const {
      return getpid() != m_pid;
   }

private:
#ifdef DEBUG
   //! the queue of dbgFakeSubscription(): no connection, no session
   DLLLOCAL explicit AQQueuePriv(QoreObject* self);
#endif

   //! the process that created the object; see isForkedChild()
   const pid_t m_pid = getpid();
   // mutex for atomicity
   QoreThreadLock l;
   QoreOracleConnection *m_conn;
   Datasource *m_ds;

   QoreStringNode* m_tname;
   QoreStringNode* m_qname;
   OCI_TypeInfo *m_typeInfo;
   OCI_Enqueue *m_enqueue;
   OCI_Dequeue *m_dequeue;

   // port for automatically reconnecting subscriptions
   int m_port;
   // timeout for automatically reconnecting subscriptions
   int64 m_timeout;

   bool m_hasSubscription, valid;

   //! true if messages were posted or fetched in the current transaction
   bool m_uncommitted = false;
   //! true if the connection was lost and made again with such messages, and the caller has not been told yet
   bool m_transaction_lost = false;

   //! the object; written under m_sandbox_lock too, as the Oracle client's notification thread reads it
   QoreObject *m_self = nullptr;
   //! The pending notification owns both its weak object reference and its restore failure.
   struct SubscriptionLoss;
   std::atomic<SubscriptionLoss*> m_lost{nullptr};
#ifdef DEBUG
   //! true if the next check of the watchdog must handle the subscription as lost; see dbgForceLost()
   std::atomic<bool> m_dbg_lost{false};
#endif

   //! the sandbox of the code that started the current subscription; see getSandbox()
   std::shared_ptr<const QoreSandboxCapture> m_sandbox;
   //! the identifier of the active subscription, 0 if none; see deliverAsyncMessage()
   /** Kept when the watchdog restores the subscription, as the subscription continues; a new identifier is assigned
       by every call of startSubscription().  Also the token of the subscription in the registry of the notification
       callback (see notify()), where the subscription is registered while it is active
   */
   uint64_t m_subscription = 0;
   //! protects m_sandbox, m_subscription and the reads of m_self that are made without the object lock, so that the
   //! callback threads can read them while another thread holds the object lock
   mutable std::mutex m_sandbox_lock;

   DLLLOCAL bool pingUnlocked();
   DLLLOCAL void destructorUnlocked(ExceptionSink *xsink);
   //! Raises AQQUEUE-FORK-ERROR in a child process created with fork() after the object was created
   DLLLOCAL int checkProcess(const char* m, ExceptionSink* xsink) const;
   //! Abandons the queue's session and subscription in a child process created with fork(); see isForkedChild()
   DLLLOCAL void abandon();
   DLLLOCAL int checkValidUnlocked(const char* m, ExceptionSink* xsink);
   //! Raises an exception if messages that were not committed were lost with the connection
   /** @param m the name of the method that is not executed
       @param cause the error of the lost connection, if known
       @param xsink for the exception

       @return -1 if the exception was raised, 0 if not; it is raised once for each lost transaction
   */
   DLLLOCAL int checkTransactionUnlocked(const char* m, const char* cause, ExceptionSink* xsink);
   //! Ends the transaction: its messages were committed or rolled back, or the caller was told that it is lost
   DLLLOCAL void endTransactionUnlocked() {
      m_uncommitted = false;
      m_transaction_lost = false;
   }
   //! Notes that the connection is made again; the transaction of the lost connection was rolled back by the server
   DLLLOCAL void noteReconnectUnlocked() {
      if (m_uncommitted) {
         m_uncommitted = false;
         m_transaction_lost = true;
      }
   }
   DLLLOCAL int reconnectUnlocked(ExceptionSink* xsink);
   DLLLOCAL int reconnectSubscriptionUnlocked(ExceptionSink* xsink);
   //! Stops the subscription; releases the subscription's callback thread ID if release_callback_thread is true
   /** If release_callback_thread is true, the subscription ends (see endSubscriptionUnlocked()); otherwise it is
       restored by the caller.
   */
   DLLLOCAL int stopSubscriptionUnlocked(ExceptionSink *xsink, bool release_callback_thread);
   //! Ends the subscription after it was stopped or lost: its notifications are no longer delivered, and the
   //! subscription's callback thread ID is released
   DLLLOCAL void endSubscriptionUnlocked();
   //! Clears the identifier of the active subscription and removes it from the registry of the notification callback;
   //! no notification of the subscription is delivered afterwards
   DLLLOCAL void clearSubscriptionUnlocked();
   DLLLOCAL int connectUnlocked(ExceptionSink *xsink);
   DLLLOCAL void disconnectUnlocked(ExceptionSink *xsink);
   DLLLOCAL bool checkDequeueUnlocked(QoreObject* self, ExceptionSink *xsink);
};

#endif

