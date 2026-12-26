#pragma once
#include <stdexcept>
struct Error : std::runtime_error { using std::runtime_error::runtime_error; };
struct Base { int id = 1; virtual void hello() const; virtual ~Base(); };
typedef int (*Fn)(void);
extern int counter, counter_alias;
extern const char *const table[3];
extern thread_local int lib_tls;
int overridden(void);
int calls_overridden(void);
void thrower(int);
int catches(void (*)());
int bump(void);
int *counter_address(void);
int tls_sum(void);
int calls_back(int);
int through_pointers(int);
Fn function_address(void);
extern "C" int overridden_c(void);
extern "C" int resolved(void);
