/* SPDX-License-Identifier: GPL-3.0-or-later */
/* picture.c: "data:image/...;base64,..." as it stands in the request -> patches for the engine's eye */
#include "picture.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <string.h>

enum { SQUARES = 192 };		/* a picture is looked at as so many squares of 32 x 32 pixels, at most */
static void fit(GdkPixbufLoader *l, int w, int h, gpointer to)	/* the size it is decoded in: sides of whole squares, its shape about kept */
{
	int *size = to, W, H; double f = sqrt(SQUARES * 1024.0 / ((double)w * h));
	if (f > 2) f = 2;
	W = MAX(1, w * f / 32 + 0.5); H = MAX(1, h * f / 32 + 0.5);
	while (W * H > SQUARES * 1.1) if (W > H) W--; else H--;
	size[0] = W * 32; size[1] = H * 32;
	gdk_pixbuf_loader_set_size(l, size[0], size[1]);
}
int picture_patches(const char *url, struct shared *s)
{
	const char *b = strstr(url, ";base64,"), *e = b ? strchr(b, '"') : NULL; int size[2] = { 0 }, ok = 0; gsize n;
	if (!e) return 0;
	b += 8;
	char *t = g_strndup(b, e - b);
	for (char *r = t, *w = t;; r++) { if (*r == '\\') continue; if (!(*w++ = *r)) break; }		/* "\/" in JSON */
	guchar *raw = g_base64_decode_inplace(t, &n);
	GdkPixbufLoader *l = gdk_pixbuf_loader_new();
	g_signal_connect(l, "size-prepared", G_CALLBACK(fit), size);
	ok = gdk_pixbuf_loader_write(l, raw, n, NULL);
	ok &= gdk_pixbuf_loader_close(l, NULL);
	GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL, *own = NULL;
	if (p && size[0] && (gdk_pixbuf_get_width(p) != size[0] || gdk_pixbuf_get_height(p) != size[1]))	/* a loader that does not scale */
		p = own = gdk_pixbuf_scale_simple(p, size[0], size[1], GDK_INTERP_BILINEAR);
	if (p && size[0]) {
		const guchar *d = gdk_pixbuf_read_pixels(p); const int c = gdk_pixbuf_get_n_channels(p), line = gdk_pixbuf_get_rowstride(p); int8_t *o = s->patches;
		for (int by = 0; by < size[1]; by += 32) for (int bx = 0; bx < size[0]; bx += 32) for (int q = 0; q < 4; q++) for (int k = 0; k < 3; k++) for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
			const guchar *a = d + (size_t)(by + q / 2 * 16 + y) * line + (bx + q % 2 * 16 + x) * c;
			*o++ = (int8_t)((c == 4 ? (a[k] * a[3] + 255 * (255 - a[3])) / 255 : a[k]) - 128);	/* what is see-through lies on white */
		}
		s->down = size[1] / 16; s->across = size[0] / 16;
	} else ok = 0;
	g_clear_object(&own); g_object_unref(l); g_free(t);
	return ok;
}
