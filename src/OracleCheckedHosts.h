/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    OracleCheckedHosts.h

    Qore Programming Language

    Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#ifndef _QORE_ORACLE_CHECKED_HOSTS_H
#define _QORE_ORACLE_CHECKED_HOSTS_H

/** @file OracleCheckedHosts.h the host names of the addresses that were checked before a connection

    The Qore library resolves each host of a connection once, checks the addresses, and the driver connects to these
    addresses only.  A policy can allow a server by its host name, so the check of the address that the client is
    connected to needs the name that gave the address.  The names are kept here for one attach; nothing is resolved
    again.  This file uses nothing of Qore, so that test/checked-hosts.cpp can test it on its own.
*/

#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

class OracleCheckedHosts {
public:
    //! removes all addresses
    void clear() {
        hosts.clear();
    }

    //! adds a numeric address that the given host was resolved to; returns false if the address is not numeric
    bool add(const char* host, const char* address) {
        struct addrinfo hints = {};
        // nothing is resolved
        hints.ai_flags = AI_NUMERICHOST;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = nullptr;
        if (getaddrinfo(address, nullptr, &hints, &res) || !res) {
            return false;
        }
        struct Holder {
            struct addrinfo* p;
            ~Holder() {
                freeaddrinfo(p);
            }
        } holder{res};
        std::string key = getKey(res->ai_addr);
        if (key.empty()) {
            return false;
        }
        hosts.emplace_back(std::move(key), host);
        return true;
    }

    //! returns the hosts that gave the address, each once, in the order of the connection; the port does not matter
    std::vector<std::string> get(const struct sockaddr* addr) const {
        std::vector<std::string> rv;
        const std::string key = getKey(addr);
        if (key.empty()) {
            return rv;
        }
        for (const auto& i : hosts) {
            if (i.first != key) {
                continue;
            }
            bool found = false;
            for (const std::string& name : rv) {
                if (name == i.second) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                rv.push_back(i.second);
            }
        }
        return rv;
    }

private:
    //! (address, host)
    std::vector<std::pair<std::string, std::string>> hosts;

    //! returns the bytes of the address, an IPv4 address mapped to IPv6 as IPv4, or nothing for another family
    static std::string getKey(const struct sockaddr* addr) {
        if (addr->sa_family == AF_INET) {
            struct sockaddr_in a;
            memcpy(&a, addr, sizeof a);
            return std::string(reinterpret_cast<const char*>(&a.sin_addr), sizeof a.sin_addr);
        }
        if (addr->sa_family != AF_INET6) {
            return std::string();
        }
        struct sockaddr_in6 a;
        memcpy(&a, addr, sizeof a);
        const char* bytes = reinterpret_cast<const char*>(&a.sin6_addr);
        if (IN6_IS_ADDR_V4MAPPED(&a.sin6_addr)) {
            return std::string(bytes + 12, 4);
        }
        // the same link-local address on another interface is another address
        return std::string(bytes, sizeof a.sin6_addr)
            + std::string(reinterpret_cast<const char*>(&a.sin6_scope_id), sizeof a.sin6_scope_id);
    }
};

#endif
