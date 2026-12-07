#ifndef BANBANHMI_ES3C28P_CONNECTIVITY_H
#define BANBANHMI_ES3C28P_CONNECTIVITY_H

#include <functional>

// Server reachability (spec 007 R4, contracts/device-protocol.md 1b), judged passively from traffic the board
// already makes: the printer bridge reports the outcome of every print poll. There is no probe of its own any
// more: the old monitor opened a fresh HTTPS connection every 4 s while idle (a TLS handshake each time, at the
// wake word engine's priority) and never read the body ("expected 11 bytes" in the log).
// Two failed polls in a row (each already retried once) mean "offline"; the first answered poll clears it.
// Wi-Fi loss is reported as a failure too. `on_change(offline)` runs on the reporting task, only on a flip.
void StartConnectivityMonitor(std::function<void(bool offline)> on_change);

bool IsServerOffline();

// Called by the printer bridge after each poll attempt: `reached` = the server answered with an HTTP status.
void ReportServerContact(bool reached);

// The printer bridge registers how to cut its wait short, so a probe request is answered by the next poll.
void SetConnectivityWaker(std::function<void()> waker);

// Asks for an immediate poll (spec 019 R5, FR-017, the THỬ LẠI button). Non-blocking (safe from LVGL
// callbacks) and rate-limited to at most once per 1,000 ms.
void TriggerConnectivityProbeNow();

#endif  // BANBANHMI_ES3C28P_CONNECTIVITY_H
