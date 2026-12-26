/*
 * Phase 1 Go/No-Go benchmarks and prototypes:
 *   bench mem                       - detailed internal RAM, DMA, and PSRAM report
 *   bench ui [pill|panel|swipe|all] [secs]
 *                                   - measures frame times (p50/p95/max, % <= 33.2 ms, > 50 ms)
 *   bench coex [broker_uri] [secs]  - BLE + WiFi + MQTT coexistence memory & latency test
 *   bench bl [on|off]               - verify V3.0 EXIO2 backlight on/off
 *   bench buzzer [ms]               - brief onboard buzzer (EXIO6) test
 */
#pragma once

void phase1_bench_register_console(void);
