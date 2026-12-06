#pragma once

#include <stddef.h>
#include <stdint.h>

typedef uint32_t in_addr_t;
typedef uint16_t in_port_t;
typedef unsigned int socklen_t;

struct in_addr { in_addr_t s_addr; };
struct in6_addr { uint8_t s6_addr[16]; };
struct sockaddr { uint8_t sa_len; uint8_t sa_family; char sa_data[14]; };
struct alignas(8) sockaddr_storage { uint8_t ss_len; uint8_t ss_family; uint8_t padding[126]; };
struct sockaddr_in {
    uint8_t sin_len;
    uint8_t sin_family;
    in_port_t sin_port;
    struct in_addr sin_addr;
    uint8_t sin_zero[8];
};
#ifndef LWIP_IPV6
#define LWIP_IPV6 1
#endif
#if LWIP_IPV6
struct sockaddr_in6 {
    uint8_t sin6_len;
    uint8_t sin6_family;
    in_port_t sin6_port;
    uint32_t sin6_flowinfo;
    struct in6_addr sin6_addr;
    uint32_t sin6_scope_id;
};
#endif

#define AF_INET 2
#if LWIP_IPV6
#define AF_INET6 10
#endif
#define SOCKADDR_LEN(address) (static_cast<socklen_t>(sizeof(address)))
#define INET_ADDRSTRLEN 16
#if LWIP_IPV6
#define INET6_ADDRSTRLEN 46
#endif

int host_getpeername(int fd, struct sockaddr* address, socklen_t* addressBytes);
int host_getsockname(int fd, struct sockaddr* address, socklen_t* addressBytes);
const char* host_inet_ntop(int family, const void* source, char* destination, socklen_t capacity);
#define getpeername host_getpeername
#define getsockname host_getsockname
#define inet_ntop host_inet_ntop
