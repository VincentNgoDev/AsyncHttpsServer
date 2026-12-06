#include "AsyncHttpsServer.h"
#include "host_stubs/stub_runtime.h"

#include <atomic>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; \
    std::exit(1); \
} } while (0)

using async_https::RequestView;
using async_https::Status;

static bool cancelled(void* context) {
    return *static_cast<bool*>(context);
}

static bool test_ipv4_and_exact_capacity() {
    httpd_req_t request{};
    request.socket = 100;
    hostSetSocketAddress(100, true, "192.0.2.17");
    hostSetSocketAddress(100, false, "198.51.100.8");
    RequestView view;
    view.socket = 100;
    view.bindRequest(&request, 64);

    char remote[12] = "dirty-data";
    CHECK(view.copyRemoteAddress(remote, sizeof(remote)) == Status::Ok);
    CHECK(std::strcmp(remote, "192.0.2.17") == 0);
    char exactCapacity[11] = "dirty-data";
    CHECK(view.copyRemoteAddress(exactCapacity, sizeof(exactCapacity)) == Status::Ok);
    CHECK(std::strcmp(exactCapacity, "192.0.2.17") == 0);
    char local[14] = {};
    CHECK(view.copyLocalAddress(local, sizeof(local)) == Status::Ok);
    CHECK(std::strcmp(local, "198.51.100.8") == 0);

    char shortBuffer[11] = "dirty-data";
    CHECK(view.copyRemoteAddress(shortBuffer, 10) == Status::BufferTooSmall);
    CHECK(shortBuffer[0] == '\0');
    hostInvalidateSocket(100);
    return true;
}

#if LWIP_IPV6
static bool test_ipv6() {
    httpd_req_t request{};
    request.socket = 101;
    hostSetSocketAddress(101, true, "2001:db8::1");
    hostSetSocketAddress(101, false, "::1");
    RequestView view;
    view.socket = 101;
    view.bindRequest(&request, 64);
    char remote[12] = {};
    char local[4] = {};
    CHECK(view.copyRemoteAddress(remote, sizeof(remote)) == Status::Ok);
    CHECK(std::strcmp(remote, "2001:db8::1") == 0);
    CHECK(view.copyLocalAddress(local, sizeof(local)) == Status::Ok);
    CHECK(std::strcmp(local, "::1") == 0);
    hostInvalidateSocket(101);
    return true;
}

#endif

static bool test_invalid_arguments_socket_and_cancellation() {
    httpd_req_t request{};
    request.socket = -1;
    RequestView view;
    view.bindRequest(&request, 64);
    char output[32] = "dirty";
    CHECK(view.copyRemoteAddress(nullptr, sizeof(output)) == Status::InvalidArgument);
    CHECK(view.copyRemoteAddress(output, 0) == Status::InvalidArgument);
    CHECK(output[0] == 'd');
    CHECK(view.copyRemoteAddress(output, sizeof(output)) == Status::InvalidState);
    CHECK(output[0] == '\0');

    request.socket = 103;
    view.socket = 103;
    std::strcpy(output, "dirty");
    CHECK(view.copyRemoteAddress(output, sizeof(output)) == Status::IdFError);
    CHECK(output[0] == '\0');

    request.socket = -1;
    view.socket = -1;
    bool isCancelled = true;
    view.bindRequest(&request, 64, cancelled, &isCancelled);
    std::strcpy(output, "dirty");
    CHECK(view.copyRemoteAddress(output, sizeof(output)) == Status::Cancelled);
    CHECK(output[0] == '\0');

    RequestView missingRequest;
    missingRequest.bindRequest(nullptr, 64);
    CHECK(missingRequest.copyRemoteAddress(nullptr, 0) == Status::InvalidState);
    std::strcpy(output, "dirty");
    CHECK(missingRequest.copyRemoteAddress(output, sizeof(output)) == Status::InvalidState);
    CHECK(output[0] == '\0');
    return true;
}

static bool test_concurrent_views_are_isolated() {
    const char* expected[] = {"192.0.2.31", "192.0.2.32", "192.0.2.33", "192.0.2.34"};
    std::vector<std::thread> threads;
    std::atomic<bool> ok{true};
    for (int i = 0; i < 4; ++i) {
        hostSetSocketAddress(110 + i, true, expected[i]);
        threads.emplace_back([&, i] {
            httpd_req_t request{};
            request.socket = 110 + i;
            RequestView view;
            view.socket = 110 + i;
            view.bindRequest(&request, 64);
            char output[16] = {};
            if (view.copyRemoteAddress(output, sizeof(output)) != Status::Ok ||
                std::strcmp(output, expected[i]) != 0) ok.store(false);
        });
    }
    for (std::thread& thread : threads) thread.join();
    for (int i = 0; i < 4; ++i) hostInvalidateSocket(110 + i);
    CHECK(ok.load());
    return true;
}

int main() {
    CHECK(test_ipv4_and_exact_capacity());
#if LWIP_IPV6
    CHECK(test_ipv6());
#endif
    CHECK(test_invalid_arguments_socket_and_cancellation());
    CHECK(test_concurrent_views_are_isolated());
    std::cout << "Request address API tests: PASS\n";
    return 0;
}
