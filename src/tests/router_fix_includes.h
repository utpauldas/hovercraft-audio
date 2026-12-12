// Hovercraft Audio - what router_fix_tests.inc needs (1.0.0 bug round, 2026-12-13).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include "../router/device.h"
#include "../router/drift_buffer.h"
#include "../router/router_logic.h"
