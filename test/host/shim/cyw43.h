#pragma once
struct cyw43_t {};
extern cyw43_t cyw43_state;
#define CYW43_ITF_STA 0
#define CYW43_LINK_JOIN 1
int cyw43_wifi_link_status(cyw43_t *, int);
