/*  checked-hosts.cpp Copyright (C) 2026 Qore Technologies, s.r.o.

    Unit tests of the host names of the addresses that were checked before a connection (src/OracleCheckedHosts.h); the
    header needs neither Qore nor an Oracle client.  Run by oracle-checked-hosts.qtest and test_checked_hosts.py.
*/

#include "../src/OracleCheckedHosts.h"

#include <arpa/inet.h>

#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAILED: %s\n", label);
    }
}

//! returns the hosts of an address, separated by commas
static std::string get(const OracleCheckedHosts& hosts, const char* address, int port = 1521, unsigned scope = 0) {
    struct sockaddr_storage addr = {};
    struct sockaddr_in* v4 = reinterpret_cast<struct sockaddr_in*>(&addr);
    struct sockaddr_in6* v6 = reinterpret_cast<struct sockaddr_in6*>(&addr);
    if (inet_pton(AF_INET, address, &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(port);
    } else if (inet_pton(AF_INET6, address, &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(port);
        v6->sin6_scope_id = scope;
    }
    std::string rv;
    for (const std::string& name : hosts.get(reinterpret_cast<struct sockaddr*>(&addr))) {
        rv += (rv.empty() ? "" : ",") + name;
    }
    return rv;
}

int main() {
    OracleCheckedHosts hosts;
    check(get(hosts, "192.0.2.1") == "", "nothing was added");

    check(hosts.add("one.example.com", "192.0.2.1"), "an IPv4 address");
    check(hosts.add("one.example.com", "2001:db8::1"), "an IPv6 address");
    check(hosts.add("two.example.com", "192.0.2.2"), "another host");
    check(hosts.add("two.example.com", "192.0.2.1"), "an address of two hosts");
    check(hosts.add("one.example.com", "192.0.2.1"), "a host and address given twice");
    check(hosts.add("192.0.2.3", "192.0.2.3"), "a numeric host");
    check(hosts.add("mapped.example.com", "::ffff:192.0.2.4"), "a mapped address");
    // a name is never resolved here
    check(!hosts.add("one.example.com", "localhost"), "a name in place of an address");
    check(!hosts.add("one.example.com", ""), "an empty address");

    check(get(hosts, "192.0.2.1") == "one.example.com,two.example.com", "each host once, in order");
    check(get(hosts, "192.0.2.1", 1522) == "one.example.com,two.example.com", "the port does not matter");
    check(get(hosts, "192.0.2.2") == "two.example.com", "an address of one host");
    check(get(hosts, "192.0.2.3") == "192.0.2.3", "the numeric host");
    check(get(hosts, "192.0.2.5") == "", "an address that no host gave");
    check(get(hosts, "2001:db8::1") == "one.example.com", "the IPv6 address");
    check(get(hosts, "2001:db8::2") == "", "an IPv6 address that no host gave");
    check(get(hosts, "::ffff:192.0.2.2") == "two.example.com", "an IPv4 address in its mapped form");
    check(get(hosts, "192.0.2.4") == "mapped.example.com", "a mapped address in its IPv4 form");
    check(get(hosts, "127.0.0.1") == "", "the name that was refused gave nothing");

    check(hosts.add("local.example.com", "fe80::1"), "a link-local address");
    check(get(hosts, "fe80::1") == "local.example.com", "the link-local address");
    check(get(hosts, "fe80::1", 1521, 7) == "", "the link-local address of another interface");

    struct sockaddr_storage other = {};
    other.ss_family = AF_UNIX;
    check(hosts.get(reinterpret_cast<struct sockaddr*>(&other)).empty(), "another address family");

    hosts.clear();
    check(get(hosts, "192.0.2.1") == "", "cleared");

    if (failures) {
        printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("all host checks passed (%d)\n", checks);
    return 0;
}
