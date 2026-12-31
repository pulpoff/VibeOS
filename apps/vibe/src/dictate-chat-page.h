/* dictate-chat-page: "Chat model", from Vibe's Settings: whose model Vibe chats with (dictate-provider.h), what that
 * one needs (a server's address, an API key, a model), and a test of the connection (dictate-check.h).
 *
 * It is laid out as Apple's Liquid Glass guidelines have it: the content is plain rows on cards, and only the one
 * action that floats over them, Test connection, is glass, a tinted capsule in reach of the thumb, with the rows
 * fading out under it. GTK does not blur what is behind a widget, so the glass is tinted enough to be read over any
 * row, and with High contrast it is not see-through at all (vibe.css, .vibe-glass). */
#pragma once

#include <gtk/gtk.h>
#include <vibeos.h>

G_BEGIN_DECLS

GtkWidget *dictate_chat_page_new (GtkWidget *window, VibeosPageStack *pages);
/* whether something of it was changed or tested since this was last asked: what the chat's model had read by then may
 * not be there any more */
gboolean   dictate_chat_changed  (void);
/* the model on the phone's chip that looks at photos offered for download, over `window` (nothing to offer where it is
 * on its way or there) */
void       dictate_chat_offer_eyes (GtkWidget *window);
/* who Vibe chats with now, for the row that opens the page */
char      *dictate_chat_summary  (void);

G_END_DECLS
