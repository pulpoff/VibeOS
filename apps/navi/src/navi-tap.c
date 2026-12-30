/* navi-tap: see navi-tap.h */
#include "navi-tap.h"
#include "navi-geo.h"
#include "navi-poi.h"

#include <json-glib/json-glib.h>
#include <math.h>

NaviTap
navi_tap_decide (const NaviTapState *s)
{
  /* the window's own, and the drive's map, which a stray touch must not change */
  if (s->owned || s->mode == NAVI_MODE_DRIVE || s->mode == NAVI_MODE_ARRIVED)
    return NAVI_TAP_NOTHING;
  if (s->long_press)
    return NAVI_TAP_PIN;
  /* a double tap's second is the map's (it zooms in, or flies to the card's place: on_double_tap) */
  if (s->presses != 1)
    return NAVI_TAP_NOTHING;
  if (s->mode == NAVI_MODE_ROUTES)
    return NAVI_TAP_ROUTE;
  /* the dot is drawn over the map: it wins over a place beneath it */
  if (s->on_car)
    return NAVI_TAP_HERE;
  if (s->on_place)
    return NAVI_TAP_OPEN;
  return s->mode == NAVI_MODE_PLACE ? NAVI_TAP_CLOSE : NAVI_TAP_NOTHING;
}

const char *
navi_tap_name (NaviTap tap)
{
  switch (tap) {
  case NAVI_TAP_NOTHING: return "nothing";
  case NAVI_TAP_OPEN: return "open";
  case NAVI_TAP_HERE: return "here";
  case NAVI_TAP_CLOSE: return "close";
  case NAVI_TAP_PIN: return "pin";
  case NAVI_TAP_ROUTE: return "route";
  }
  return "?";
}

static const char *
string_member (JsonObject *o, const char *name)
{
  JsonNode *node = o ? json_object_get_member (o, name) : NULL;
  if (!node || !JSON_NODE_HOLDS_VALUE (node) || json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;
  const char *s = json_node_get_string (node);
  return s && *s ? s : NULL;
}

/* a feature's point: a Point's, or a MultiPoint's first */
static gboolean
feature_point (JsonObject *f, double *lat, double *lng)
{
  JsonNode *gn = json_object_get_member (f, "geometry");
  JsonObject *g = gn && JSON_NODE_HOLDS_OBJECT (gn) ? json_node_get_object (gn) : NULL;
  JsonNode *cn = g ? json_object_get_member (g, "coordinates") : NULL;
  JsonArray *c = cn && JSON_NODE_HOLDS_ARRAY (cn) ? json_node_get_array (cn) : NULL;
  if (c && json_array_get_length (c) && JSON_NODE_HOLDS_ARRAY (json_array_get_element (c, 0)))
    c = json_array_get_array_element (c, 0);
  if (!c || json_array_get_length (c) < 2 || !JSON_NODE_HOLDS_VALUE (json_array_get_element (c, 0)) ||
      !JSON_NODE_HOLDS_VALUE (json_array_get_element (c, 1)))
    return FALSE;
  *lng = json_array_get_double_element (c, 0);
  *lat = json_array_get_double_element (c, 1);
  return isfinite (*lat) && isfinite (*lng) && fabs (*lat) <= 90 && fabs (*lng) <= 180;
}

/* a feature as a place: a point of interest or a place's label; NULL for anything else */
static NaviPlace *
feature_place (JsonObject *f)
{
  JsonNode *pn = json_object_get_member (f, "properties");
  JsonObject *p = pn && JSON_NODE_HOLDS_OBJECT (pn) ? json_node_get_object (pn) : NULL;
  double lat, lng;
  if (!p || !feature_point (f, &lat, &lng))
    return NULL;
  const char *layer = string_member (p, "navi:layer"), *cls = string_member (p, "class");
  if (!g_strcmp0 (layer, "poi")) {
    const char *group = navi_poi_group (cls, string_member (p, "subclass"));
    const char *name = string_member (p, "name:latin");
    NaviPlace *place = navi_place_new (NAVI_PLACE_POI, name ? name : string_member (p, "name"), NULL, lat, lng);
    place->category = g_strdup (group ? group : cls);
    return place;
  }
  if (!g_strcmp0 (layer, "place")) {
    /* the name its label shows (the style's "text-field") */
    const char *name = string_member (p, "name");
    if (!name)
      return NULL;
    NaviPlace *place = navi_place_new (NAVI_PLACE_LOCALITY, name, NULL, lat, lng);
    place->category = g_strdup (cls);
    return place;
  }
  return NULL;
}

/* of the features in `json`: the first (the topmost), or with `nearest` the one drawn nearest to (x, y) (the topmost
 * of those as near) */
static NaviPlace *
pick_from (const char *json, double x, double y, gboolean nearest, NaviTapProject project, gpointer data)
{
  if (!json)
    return NULL;
  g_autoptr (JsonParser) parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, json, -1, NULL))
    return NULL;
  JsonNode *root = json_parser_get_root (parser);
  JsonObject *o = root && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
  JsonNode *fn = o ? json_object_get_member (o, "features") : NULL;
  JsonArray *features = fn && JSON_NODE_HOLDS_ARRAY (fn) ? json_node_get_array (fn) : NULL;
  NaviPlace *best = NULL;
  double best_d = G_MAXDOUBLE;
  for (guint i = 0; features && i < json_array_get_length (features); i++) {
    JsonNode *node = json_array_get_element (features, i);
    if (!JSON_NODE_HOLDS_OBJECT (node))
      continue;
    NaviPlace *place = feature_place (json_node_get_object (node));
    if (!place)
      continue;
    if (!nearest)
      return place;
    double sx, sy;
    project (place->lat, place->lng, &sx, &sy, data);
    double d = isnan (sx) || isnan (sy) ? G_MAXDOUBLE / 2 : hypot (sx - x, sy - y);
    if (d < best_d) {
      g_clear_pointer (&best, navi_place_free);
      best = place;
      best_d = d;
    } else {
      navi_place_free (place);
    }
  }
  return best;
}

NaviPlace *
navi_tap_pick (const char *under, const char *near, double x, double y, NaviTapProject project, gpointer data)
{
  NaviPlace *place = pick_from (under, x, y, FALSE, project, data);
  return place ? place : pick_from (near, x, y, TRUE, project, data);
}

char *
navi_tap_coordinates (double lat, double lng)
{
  char a[G_ASCII_DTOSTR_BUF_SIZE], b[G_ASCII_DTOSTR_BUF_SIZE];
  /* in a left-to-right isolate (U+2066 ... U+2069): a Hebrew card would otherwise show the longitude first */
  return g_strdup_printf ("⁦%s, %s⁩", g_ascii_formatd (a, sizeof a, "%.5f", lat),
                          g_ascii_formatd (b, sizeof b, "%.5f", lng));
}

NaviPlace *
navi_tap_pin (const char *name, double lat, double lng)
{
  g_autofree char *where = navi_tap_coordinates (lat, lng);
  return navi_place_new (NAVI_PLACE_POINT, name, where, lat, lng);
}

NaviPlace *
navi_tap_named (const NaviPlace *pin, const NaviPlace *found)
{
  if (!pin || !found || !found->name || !*found->name)
    return NULL;
  NaviPlace *place;
  if (found->kind == NAVI_PLACE_POI && found->detail && *found->detail) {
    /* the point of interest nearest (a shop, a memorial's stone) is not what was pressed (a tap on its icon is): its
     * address is, Photon's detail of it ("Holzmarktstraße 12, Mitte, Berlin": the street first) */
    const char *comma = strstr (found->detail, ", ");
    g_autofree char *street = comma ? g_strndup (found->detail, comma - found->detail) : g_strdup (found->detail);
    place = navi_place_new (NAVI_PLACE_ADDRESS, street, comma && comma[2] ? comma + 2 : NULL, pin->lat, pin->lng);
  } else {
    place = navi_place_copy (found);
  }
  place->lat = pin->lat;
  place->lng = pin->lng;
  return place;
}

char *
navi_tap_address (const NaviPlace *found)
{
  if (!found || !found->name)
    return NULL;
  /* the street and number with where it is; for a point of interest or a place, only where it is */
  if (found->kind == NAVI_PLACE_ADDRESS || found->kind == NAVI_PLACE_STREET)
    return found->detail ? g_strdup_printf ("%s, %s", found->name, found->detail) : g_strdup (found->name);
  return g_strdup (found->detail);
}

const char *
navi_tap_locality_detail (const NaviPlace *label, GPtrArray *found)
{
  if (!label || !label->name || !found)
    return NULL;
  g_autofree char *name = navi_search_fold (label->name);
  /* the label's own place first (a town of the same name further off is another town), then any place near it */
  for (int pass = 0; pass < 2; pass++)
    for (guint i = 0; i < found->len; i++) {
      const NaviPlace *p = found->pdata[i];
      if (p->kind != NAVI_PLACE_LOCALITY || !p->detail || !p->name)
        continue;
      double d = navi_geo_distance (label->lat, label->lng, p->lat, p->lng);
      g_autofree char *other = navi_search_fold (p->name);
      if (pass == 0 ? d < 60000 && !g_strcmp0 (name, other) : d < 25000)
        return p->detail;
    }
  return NULL;
}

void
navi_tap_route_request (NaviRouteRequest *req, double from_lat, double from_lng, double heading,
                        const NaviPlace *dest, const NaviPlace *via)
{
  req->from_lat = from_lat;
  req->from_lng = from_lng;
  req->from_heading = heading;
  req->to_lat = dest->lat;
  req->to_lng = dest->lng;
  req->have_via = via != NULL;
  req->via_lat = via ? via->lat : 0;
  req->via_lng = via ? via->lng : 0;
}
