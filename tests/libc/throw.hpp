#pragma once

struct Base {
    virtual ~Base() = default;
};

struct Failure : Base {
    int value;

    explicit Failure(int n) : value(n) {}
};

struct Scope {
    int &state;

    ~Scope() { ++state; }
};

void library_raise(int &state);
bool library_catch(void (*raise)(int &), int &state);
void library_register(int &state);
