/* The Scan card page: the camera, a frame to hold the card in, and the card's number and expiry read off the picture
 * by themselves, with nothing to press. The pictures stay in memory and go to tesseract through a pipe. */
#ifndef VIBEOS_WALLET_SCAN_H
#define VIBEOS_WALLET_SCAN_H

#include <gtk/gtk.h>

/* `exp` (MM/YY) is NULL when only the number could be read. Called while the page is still open, once */
typedef void (*WalletScanDoneFunc) (const char *pan, const char *exp, gpointer data);

/* a page for the VibeosPageStack it is pushed on, which it leaves by itself when the card is read */
GtkWidget *wallet_scan_page_new (WalletScanDoneFunc done, gpointer data);

/* the application's shutdown: waits for a camera that is still closing (cam-shutdown.h) */
void       wallet_scan_shutdown (void);

#endif
