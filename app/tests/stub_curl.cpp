// En la consola lo pone src/net/console_curl.c; en la PC alcanza con esto.
#include <curl/curl.h>

#include <atomic>

std::atomic<int> test_ipv6{1}; // net_test.cpp lo apaga: una consola sin IPv6
extern "C" int console_curl_has_ipv6(void) { return test_ipv6.load(); }
extern "C" void console_curl_setup(CURL *easy) { curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L); }
