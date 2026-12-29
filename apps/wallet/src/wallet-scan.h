/* Camera card scanner: live preview, capture, OCR with tesseract, return
 * a normalized card number and expiry. */
#ifndef VIBEOS_WALLET_SCAN_H
#define VIBEOS_WALLET_SCAN_H

#include <gtk/gtk.h>
#include <glib.h>

typedef void (*WalletScanDoneFunc)(const char *pan, const char *exp, gpointer data);

void wallet_scan_present (GtkWidget *parent, WalletScanDoneFunc done, gpointer data);

#endif
