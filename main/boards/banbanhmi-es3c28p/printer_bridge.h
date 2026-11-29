#ifndef BANBANHMI_ES3C28P_PRINTER_BRIDGE_H
#define BANBANHMI_ES3C28P_PRINTER_BRIDGE_H

// Register MCP tools self.printer.print_job, self.printer.job_status, and self.printer.check,
// and start the low-priority printer_bridge FreeRTOS task. Safe to call during board init.
void RegisterPrinterBridgeTools();

#endif  // BANBANHMI_ES3C28P_PRINTER_BRIDGE_H
