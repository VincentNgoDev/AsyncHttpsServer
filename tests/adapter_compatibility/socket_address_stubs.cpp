#include <lwip/sockets.h>

int host_getpeername(int, sockaddr*, socklen_t*) { return -1; }
int host_getsockname(int, sockaddr*, socklen_t*) { return -1; }
const char* host_inet_ntop(int, const void*, char*, socklen_t) { return nullptr; }
