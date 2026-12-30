/* navi-tap: what a touch on the map is on, and what it does, decided without GTK (navi-window.c does it).
 *
 * As in Google Maps and Organic Maps:
 *
 *   a tap on a point of interest's marker      its card (what it is, its address once Photon names it, how far it is),
 *   or on a place's label (a city, a suburb)   a pin on it; the card's Go (Navigate) asks for the routes there
 *   a tap on the car's own dot                 a card for where the car is: Save, Set as Home, Set as Work, no Go
 *   a tap on empty map, a card open            the card and its pin go; the map stays where the user put it
 *   a long press anywhere                      a dropped pin there, its card named by the nearest address (Photon's
 *                                              /reverse), its coordinates until then or without one
 *
 * The card and its pin stay through pans and zooms. While driving and on the arrived screen the map's taps are left
 * alone; in the routes' preview a tap selects another route (navi-window.c) and a long press drops a new pin. */
#pragma once

#include "navi-back.h"
#include "navi-route.h"
#include "navi-search.h"

G_BEGIN_DECLS

/* a fingertip's reach around a tap, in dp (the map's widget pixels): half of Android's 48 dp touch target */
#define NAVI_TAP_REACH 24

typedef enum {
  NAVI_TAP_NOTHING, /* left alone: driving, arrived, a double tap's second (the map's zoom), the window's header */
  NAVI_TAP_OPEN,    /* the place under the finger: its card, a pin on it */
  NAVI_TAP_HERE,    /* the car's own dot: a card for where the car is */
  NAVI_TAP_CLOSE,   /* empty map under a card: the card and its pin go, once the tap is no double tap's first */
  NAVI_TAP_PIN,     /* a long press: a pin dropped there */
  NAVI_TAP_ROUTE,   /* the routes' preview: the tap may be on another route, which it selects */
} NaviTap;

typedef struct {
  NaviMode mode;
  guint presses;      /* 1 for a tap, 2 for a double tap's second; a long press's is 1 */
  gboolean long_press;
  gboolean owned;     /* the window's header took the touch (a tablet's window of its own) */
  gboolean on_car;    /* the car's dot is under the finger */
  gboolean on_place;  /* navi_tap_pick () found a place */
} NaviTapState;

NaviTap navi_tap_decide (const NaviTapState *state);
/* the action's name, for logs and tests */
const char *navi_tap_name (NaviTap tap);

/* where a point on the map is drawn, in the map's widget pixels */
typedef void (*NaviTapProject) (double lat, double lng, double *x, double *y, gpointer data);

/* The place a tap at (x, y) is on, from navi_map_query_features ()'s answers for the points of interest's and the
 * places' label layers: `under`, what is drawn at the point itself (topmost first), wins with its topmost; else of
 * `near`, what is drawn within NAVI_TAP_REACH of it, the one drawn nearest. Either may be NULL.
 *
 * A point of interest (the tiles' "poi" layer) is a NAVI_PLACE_POI with its group (navi-poi.h) as the category, or its
 * class where Navi has no group for it, and its name (the Latin one first, as its label shows it), or no name (NULL,
 * for the caller to call it by its kind). A place's label (the "place" layer) is a NAVI_PLACE_LOCALITY with its class
 * ("city", "town", "village", "suburb", ...) as the category and the name its label shows; one with no name is
 * passed by. Both are at their feature's point. NULL for none. */
NaviPlace *navi_tap_pick (const char *under, const char *near, double x, double y, NaviTapProject project,
                          gpointer data);

/* A dropped pin at (lat, lng), named "Dropped pin" (`name`, the caller's translation), its coordinates as its
 * detail until an address names it */
NaviPlace *navi_tap_pin (const char *name, double lat, double lng);
/* (lat, lng) as the card shows it: "52.51630, 13.37770", kept in that order in a right-to-left language */
char *navi_tap_coordinates (double lat, double lng);
/* The pin or the car's place named by what Photon's /reverse `found` there: its name, detail and kind, at the pin's
 * own point (not where the address is), so the routes go where the user pressed. A point of interest found there
 * names it by its address (its detail), not by its own name. */
NaviPlace *navi_tap_named (const NaviPlace *pin, const NaviPlace *found);
/* A point of interest's address from what /reverse found at it: the street and number with where they are, else
 * where it is; NULL for nothing worth showing */
char *navi_tap_address (const NaviPlace *found);
/* A place label's detail (its region or country) from a search for its name near it: that of the first locality
 * found near the label (within 25 km, or 60 with the same name); NULL for none. `found` holds NaviPlace. */
const char *navi_tap_locality_detail (const NaviPlace *label, GPtrArray *found);

/* What Navigate asks the routing for (the card's Go, Home and Work, a search's result, a stop added while driving):
 * the routes from (from_lat, from_lng), heading `heading` (< 0 unknown), to `dest`'s point, through `via` (NULL for
 * none). The route options are the caller's to add. */
void navi_tap_route_request (NaviRouteRequest *request, double from_lat, double from_lng, double heading,
                             const NaviPlace *dest, const NaviPlace *via);

G_END_DECLS
