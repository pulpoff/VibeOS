/* The Add card page: laid out as Settings' wireless forms are (Wi-Fi's Add network), a row for each value on cards,
 * a tap on one asks for it in a dialog. */
#ifndef VIBEOS_WALLET_ADD_H
#define VIBEOS_WALLET_ADD_H

#include <gtk/gtk.h>

#include "wallet-store.h"

/* takes `card` and keeps it: NULL. Not kept (the caller still has `card` then): why, to be freed */
typedef char *(*WalletAddKeep) (WalletCard *card);

/* a page for the window's page stack; `keep` gets the card when Add card is pressed, and `close` runs when the page
 * is done with: the card kept, Cancel or the back arrow */
GtkWidget *wallet_add_page_new (WalletAddKeep keep, void (*close) (void));

#endif
