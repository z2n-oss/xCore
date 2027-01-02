#pragma once

namespace xc::libc {
void abandon_once();
void call_once(volatile unsigned long &flag, void *argument, void (*run)(void *));
} // namespace xc::libc
