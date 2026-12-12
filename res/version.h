// Hovercraft Audio's version: one place for the programs, the setup and the Apps list.
#pragma once
#define AR_VERSION_RC 1,0,0,0
// The version as one number, 0.3.8 -> 308 (what ASIO's getDriverVersion gives apps).
#define AR_VERSION_NUMBER_OF(a, b, c, d) ((a) * 10000 + (b) * 100 + (c))
#define AR_VERSION_NUMBER_X(v) AR_VERSION_NUMBER_OF(v)
#define AR_VERSION_NUMBER AR_VERSION_NUMBER_X(AR_VERSION_RC)
#define AR_VERSION_TEXT "1.0.0"
