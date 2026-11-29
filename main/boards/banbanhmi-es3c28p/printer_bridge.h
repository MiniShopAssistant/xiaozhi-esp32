#ifndef BANBANHMI_ES3C28P_PRINTER_BRIDGE_H
#define BANBANHMI_ES3C28P_PRINTER_BRIDGE_H

// Start the low-priority printer_bridge FreeRTOS task that polls the server over HTTP
// for print and printer-check jobs (ADR-0039). Safe to call during board init.
void StartPrinterBridge();

#endif  // BANBANHMI_ES3C28P_PRINTER_BRIDGE_H
