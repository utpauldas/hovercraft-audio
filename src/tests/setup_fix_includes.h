// Headers the setup fix tests need (1.0.0 bug round, 2026-12-13). Included at the top of unit_tests.cpp.
#pragma once
#include <thread>  // (one setup at a time: a mutex held by another thread)
