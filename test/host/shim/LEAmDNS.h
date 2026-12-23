#pragma once
struct FakeMdns { int begins = 0; bool begin(const char *) { begins++; return true; } void addService(const char *, const char *, int) {} void update() {} void enableArduino(int, bool) {} };
extern FakeMdns MDNS;
