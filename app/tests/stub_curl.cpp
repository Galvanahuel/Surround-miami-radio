// En la consola lo pone src/net/console_curl.c; en la PC alcanza con esto.
#include <curl/curl.h>
extern "C" void console_curl_setup(CURL *easy) { curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L); }
