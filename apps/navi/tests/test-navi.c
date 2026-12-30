/* Tests of Navi's logic: paths, Valhalla's answer, the guidance along a route and its prompts, the tile reader,
 * the search's folding and Photon's answer, the sun, what Back and a touch on the map do, Home and Work. No GTK, no
 * network: the route is a saved answer (Bahnhof Zoo to Potsdamer Platz in Berlin), served on 127.0.0.1 where a test
 * asks for it, and the drive is made-up fixes along it. */
#include "navi-back.h"
#include "navi-compass.h"
#include "navi-geo.h"
#include "navi-guidance.h"
#include "navi-mvt.h"
#include "navi-route.h"
#include "navi-search.h"
#include "navi-poi.h"
#include "navi-settings.h"
#include "navi-sun.h"
#include "navi-tap.h"

#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <math.h>
#include <string.h>

static GPtrArray *
load_route_file (const char *name)
{
  g_autofree char *path = g_test_build_filename (G_TEST_DIST, "data", name, NULL);
  g_autofree char *json = NULL;
  gsize len;
  g_autoptr (GError) error = NULL;
  g_assert_true (g_file_get_contents (path, &json, &len, &error));
  GPtrArray *routes = navi_route_parse (json, len, &error);
  g_assert_no_error (error);
  return routes;
}

static GPtrArray *
load_routes (void)
{
  return load_route_file ("route-zoo-potsdamer-platz.json");
}

static void
test_geo (void)
{
  /* Berlin: Brandenburger Tor to the Siegessäule, about 1.8 km west */
  double d = navi_geo_distance (52.5163, 13.3777, 52.5145, 13.3501);
  g_assert_cmpfloat (fabs (d - 1880), <, 30);
  double b = navi_geo_bearing (52.5163, 13.3777, 52.5145, 13.3501);
  g_assert_cmpfloat (fabs (b - 263.5), <, 2);
  double lat, lng;
  navi_geo_offset (52.5, 13.4, 90, 1000, &lat, &lng);
  g_assert_cmpfloat (fabs (navi_geo_distance (52.5, 13.4, lat, lng) - 1000), <, 0.5);
  g_assert_cmpfloat (navi_angle_diff (10, 350), ==, 20);
  g_assert_cmpfloat (navi_angle_diff (350, 10), ==, -20);

  /* Google's example polyline, precision 5 */
  g_autoptr (GArray) pts = g_array_new (FALSE, FALSE, sizeof (NaviPathPoint));
  g_assert_true (navi_polyline_decode ("_p~iF~ps|U_ulLnnqC_mqNvxq`@", 5, pts));
  g_assert_cmpuint (pts->len, ==, 3);
  NaviPathPoint *p = (NaviPathPoint *) pts->data;
  g_assert_cmpfloat (fabs (p[0].lat - 38.5), <, 1e-9);
  g_assert_cmpfloat (fabs (p[0].lng + 120.2), <, 1e-9);
  g_assert_cmpfloat (fabs (p[2].lat - 43.252), <, 1e-9);
  g_assert_cmpfloat (fabs (p[2].lng + 126.453), <, 1e-9);
  g_assert_cmpfloat (p[2].s, >, p[1].s);

  char *s = navi_format_distance (112);
  g_assert_cmpstr (s, ==, "110 m");
  g_free (s);
  s = navi_format_distance (1234);
  g_assert_cmpstr (s, ==, "1.2 km");
  g_free (s);
  s = navi_format_distance (15400);
  g_assert_cmpstr (s, ==, "15 km");
  g_free (s);
  s = navi_format_duration (14 * 60 + 40);
  g_assert_cmpstr (s, ==, "15 min");
  g_free (s);
  s = navi_format_duration (65 * 60);
  g_assert_cmpstr (s, ==, "1 h 5 min");
  g_free (s);

  /* the spring gets there without passing it */
  double v = 0, rate = 0, maxv = 0;
  for (int i = 0; i < 180; i++) {
    v = navi_smooth_angle (v, 90, &rate, 0.6, 1 / 60.0);
    maxv = MAX (maxv, v);
  }
  g_assert_cmpfloat (fabs (v - 90), <, 0.5);
  g_assert_cmpfloat (maxv, <=, 90.01);
  v = 350, rate = 0;
  for (int i = 0; i < 180; i++)
    v = navi_smooth_angle (v, 10, &rate, 0.6, 1 / 60.0);
  g_assert_cmpfloat (fabs (navi_angle_diff (v, 10)), <, 0.5);
}

static void
test_route_errors (void)
{
  /* Valhalla's answers without a route: off the roads (or outside the area routed), and no way between */
  static const char no_road[] = "{\"error_code\":171,\"error\":\"No suitable edges near location\","
                                "\"status_code\":400,\"status\":\"Bad Request\"}";
  static const char no_path[] = "{\"error_code\":442,\"error\":\"No path could be found for input\","
                                "\"status_code\":400,\"status\":\"Bad Request\"}";
  g_autoptr (GError) error = NULL;
  g_assert_null (navi_route_parse (no_road, -1, &error));
  g_assert_error (error, NAVI_ROUTE_ERROR, NAVI_ROUTE_ERROR_NO_ROAD);
  g_clear_error (&error);
  g_assert_null (navi_route_parse (no_path, -1, &error));
  g_assert_error (error, NAVI_ROUTE_ERROR, NAVI_ROUTE_ERROR_NO_ROUTE);
}

/* Web Mercator as MapLibre's tiler has it (geojson-vt's convert.hpp), worked out here on its own */
static void
merc (double lat, double lng, double *x, double *y)
{
  double s = sin (lat * G_PI / 180);
  *x = lng / 360 + 0.5;
  *y = 0.5 - 0.25 * log ((1 + s) / (1 - s)) / G_PI;
}

/* the route around the car while driving: its stretch, and where along it the colour starts */
static void
test_near (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  NaviRoute *r = routes->pdata[0];
  double s0, s1;

  /* the span: 100 m behind the car to 1100 m ahead, inside the route */
  navi_near_span (r->length, 2000, &s0, &s1);
  g_assert_cmpfloat (s0, ==, 1900);
  g_assert_cmpfloat (s1, ==, 3100);
  navi_near_span (r->length, 40, &s0, &s1);
  g_assert_cmpfloat (s0, ==, 0);
  g_assert_cmpfloat (s1, ==, 1140);
  navi_near_span (r->length, r->length - 300, &s0, &s1);
  g_assert_cmpfloat (s1, ==, r->length);

  /* made again once the car is 500 m into it, or before it; the last one, to the end, stays */
  navi_near_span (r->length, 2000, &s0, &s1);
  g_assert_false (navi_near_stale (r->length, s0, s1, 2000));
  g_assert_false (navi_near_stale (r->length, s0, s1, 2499));
  g_assert_true (navi_near_stale (r->length, s0, s1, 2501));
  g_assert_true (navi_near_stale (r->length, s0, s1, 1899));
  navi_near_span (r->length, 40, &s0, &s1);
  g_assert_false (navi_near_stale (r->length, s0, s1, 539));
  g_assert_true (navi_near_stale (r->length, s0, s1, 541));
  navi_near_span (r->length, r->length - 300, &s0, &s1);
  g_assert_false (navi_near_stale (r->length, s0, s1, r->length));
  /* a stretch always has 500 m of route ahead of the car before it is made again (the camera sees less) */
  for (double car = 0; car < r->length; car += 37) {
    navi_near_span (r->length, car, &s0, &s1);
    for (double c = car; c < r->length && !navi_near_stale (r->length, s0, s1, c); c += 5)
      g_assert_cmpfloat (MIN (s1, r->length) - c, >=, MIN (590, r->length - c));
  }

  /* the stretch: its ends where the route is at s0 and s1, the points between them the route's */
  navi_near_span (r->length, 2000, &s0, &s1);
  NaviPathSlice *slice = navi_path_slice_new (r->points, r->n_points, s0, s1);
  g_assert_nonnull (slice);
  g_assert_cmpuint (slice->n, >=, 2);
  g_assert_cmpfloat (slice->s[0], ==, s0);
  g_assert_cmpfloat (slice->s[slice->n - 1], ==, s1);
  double lat, lng;
  navi_path_point_at (r->points, r->n_points, s0, &lat, &lng, NULL);
  g_assert_cmpfloat_with_epsilon (slice->lat_lng[0], lat, 1e-9);
  g_assert_cmpfloat_with_epsilon (slice->lat_lng[1], lng, 1e-9);
  navi_path_point_at (r->points, r->n_points, s1, &lat, &lng, NULL);
  g_assert_cmpfloat_with_epsilon (slice->lat_lng[2 * (slice->n - 1)], lat, 1e-9);
  for (guint i = 1; i < slice->n; i++)
    g_assert_cmpfloat (slice->s[i], >=, slice->s[i - 1]);

  /* the colour's start: 0 at the stretch's start, 1 at its end, on the way as MapLibre measures the line (the
   * projected distance along it), and within a ramp step (1/255) of where the car is in metres */
  g_assert_cmpfloat (navi_path_slice_progress (slice, s0), ==, 0);
  g_assert_cmpfloat (navi_path_slice_progress (slice, s0 - 50), ==, 0);
  g_assert_cmpfloat (navi_path_slice_progress (slice, s1), ==, 1);
  double total = 0, px = 0, py = 0;
  for (guint i = 0; i < slice->n; i++) {
    double x, y;
    merc (slice->lat_lng[2 * i], slice->lat_lng[2 * i + 1], &x, &y);
    if (i)
      total += hypot (x - px, y - py);
    px = x;
    py = y;
  }
  double last = 0;
  for (double s = s0; s <= s1; s += 10) {
    double p = navi_path_slice_progress (slice, s);
    g_assert_cmpfloat (p, >=, last);
    last = p;
    g_assert_cmpfloat (fabs (p - (s - s0) / (s1 - s0)), <, 1 / 255.0);
    /* the same by the projection, from the stretch's start to the car's point */
    double along = 0;
    guint i = 0;
    for (px = 0, py = 0; i + 1 < slice->n && slice->s[i + 1] <= s; i++) {
      double ax, ay, bx, by;
      merc (slice->lat_lng[2 * i], slice->lat_lng[2 * i + 1], &ax, &ay);
      merc (slice->lat_lng[2 * i + 2], slice->lat_lng[2 * i + 3], &bx, &by);
      along += hypot (bx - ax, by - ay);
    }
    navi_path_point_at (r->points, r->n_points, s, &lat, &lng, NULL);
    double ax, ay, cx, cy;
    merc (slice->lat_lng[2 * i], slice->lat_lng[2 * i + 1], &ax, &ay);
    merc (lat, lng, &cx, &cy);
    along += hypot (cx - ax, cy - ay);
    g_assert_cmpfloat (fabs (p - along / total), <, 1e-4);
  }
  navi_path_slice_free (slice);

  /* the end of the route: a stretch of two points where s0 meets s1 */
  slice = navi_path_slice_new (r->points, r->n_points, r->length, r->length + 100);
  g_assert_cmpuint (slice->n, ==, 2);
  g_assert_cmpfloat (navi_path_slice_progress (slice, r->length), ==, 0);
  navi_path_slice_free (slice);
  g_assert_null (navi_path_slice_new (NULL, 0, 0, 10));
}

/* while driving, the frame clock rests once nothing moves: the springs come to rest, a standing car settles */
static void
test_motion (void)
{
  NaviMotion still = { 0 };
  g_assert_true (navi_motion_settled (&still));
  NaviMotion m = still;
  m.speed = 0.3; /* creeping */
  g_assert_false (navi_motion_settled (&m));
  m = still;
  m.car_gap_m = 0.4; /* the car still gliding to its fix */
  g_assert_false (navi_motion_settled (&m));
  m = still;
  m.flight = TRUE;
  g_assert_false (navi_motion_settled (&m));
  m = still;
  m.pending = TRUE;
  g_assert_false (navi_motion_settled (&m));
  m = still;
  m.arrow_gap = -2; /* the arrow turning to the compass */
  g_assert_false (navi_motion_settled (&m));

  /* the camera's springs, as the drive's frames move them at 30 a second: zoom from 15 to 17, a turn by 90 degrees,
   * the tilt: moving at first, then settled for good, within eight seconds (the zoom's spring is the slowest: two
   * levels take 7.5 s to come under 0.002 a second) */
  double zoom = 15, zoom_rate = 0, heading = 0, heading_rate = 0, pitch = 0;
  int settled_at = -1;
  for (int frame = 0; frame < 30 * 12; frame++) {
    double dt = 1 / 30.0;
    zoom = navi_smooth_value (zoom, 17, &zoom_rate, 1.6, dt);
    heading = navi_smooth_angle (heading, 90, &heading_rate, 0.6, dt);
    pitch += (50 - pitch) * (1 - exp (-dt / 0.25));
    if (fabs (pitch - 50) < 0.05)
      pitch = 50;
    NaviMotion s = { .zoom_rate = zoom_rate, .heading_rate = heading_rate, .pitch_gap = pitch - 50 };
    gboolean done = navi_motion_settled (&s);
    if (frame < 15)
      g_assert_false (done);
    if (done && settled_at < 0)
      settled_at = frame;
    if (settled_at >= 0)
      g_assert_true (done);
  }
  g_assert_cmpint (settled_at, >, 0);
  g_assert_cmpint (settled_at, <, 30 * 8);
}

/* the compass is let go while driving along the route, with a margin */
static void
test_compass_wanted (void)
{
  g_assert_false (navi_compass_wanted (FALSE, FALSE, 0, TRUE));
  g_assert_true (navi_compass_wanted (TRUE, FALSE, 30, TRUE));  /* off a route: the arrow may need it */
  g_assert_true (navi_compass_wanted (TRUE, TRUE, 0, FALSE));   /* standing on the route */
  g_assert_true (navi_compass_wanted (TRUE, TRUE, 2.5, TRUE));  /* held, under the release speed */
  g_assert_false (navi_compass_wanted (TRUE, TRUE, 3.5, TRUE)); /* driving: let go */
  g_assert_false (navi_compass_wanted (TRUE, TRUE, 2.5, FALSE)); /* let go, over the claim speed: stays so */
  g_assert_true (navi_compass_wanted (TRUE, TRUE, 1.0, FALSE)); /* slowed to a crawl: again */
  /* a queue that crawls between 1 and 3.5 m/s: one release, one claim, not one at every fix */
  gboolean held = TRUE;
  guint changes = 0;
  double speeds[] = { 2, 3.5, 2.8, 2.2, 1.7, 2.9, 3.1, 1.6, 2.0, 1.2, 2.5, 2.9 };
  for (guint i = 0; i < G_N_ELEMENTS (speeds); i++) {
    gboolean now = navi_compass_wanted (TRUE, TRUE, speeds[i], held);
    changes += now != held;
    held = now;
  }
  g_assert_cmpuint (changes, ==, 2);
}

/* the map dark while driving, whatever the dark mode; the mode's own choice otherwise */
static void
test_night_pick (void)
{
  for (int mode = NAVI_DARK_AT_NIGHT; mode <= NAVI_DARK_SYSTEM; mode++)
    for (int sun = 0; sun < 2; sun++)
      for (int sys = 0; sys < 2; sys++) {
        g_assert_true (navi_night_pick (mode, sun, sys, TRUE, TRUE));
        gboolean want = mode == NAVI_DARK_ALWAYS ? TRUE : mode == NAVI_DARK_NEVER ? FALSE
                        : mode == NAVI_DARK_SYSTEM ? sys : sun;
        g_assert_cmpint (navi_night_pick (mode, sun, sys, FALSE, TRUE), ==, want);
        g_assert_cmpint (navi_night_pick (mode, sun, sys, TRUE, FALSE), ==, want); /* drive-dark off */
      }
  /* Settings' note under the dark mode: only while the drive rule is what makes the map dark */
  for (int mode = NAVI_DARK_AT_NIGHT; mode <= NAVI_DARK_SYSTEM; mode++) {
    g_assert_cmpint (navi_drive_dark_overrides (mode, TRUE, TRUE), ==, mode != NAVI_DARK_ALWAYS);
    g_assert_false (navi_drive_dark_overrides (mode, FALSE, TRUE)); /* not driving */
    g_assert_false (navi_drive_dark_overrides (mode, TRUE, FALSE)); /* the row off */
  }
}

static void
test_route_parse (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  g_assert_cmpuint (routes->len, >=, 1);
  NaviRoute *r = routes->pdata[0];
  g_assert_cmpfloat (fabs (r->length - 5071), <, 60);
  g_assert_cmpfloat (r->time, >, 300);
  g_assert_cmpuint (r->n_maneuvers, ==, 10);
  g_assert_cmpint (r->maneuvers[0].type, ==, NAVI_TURN_START_RIGHT); /* the station is on the right */
  g_assert_cmpint (r->maneuvers[1].type, ==, NAVI_TURN_RIGHT);
  g_assert_cmpstr (r->maneuvers[1].street, ==, "Hardenbergstraße");
  g_assert_cmpstr (r->maneuvers[1].instruction, ==, "Turn right onto Hardenbergstraße.");
  g_assert_nonnull (r->maneuvers[1].verbal_pre);
  /* a name before the road number */
  g_assert_cmpstr (r->maneuvers[4].street, ==, "Straße des 17. Juni");
  g_assert_cmpstr (r->maneuvers[4].ref, ==, "B 2");
  g_assert_cmpint (r->maneuvers[9].type, ==, NAVI_TURN_DESTINATION_RIGHT);
  /* the manoeuvres in order along the path, their lengths adding up */
  double sum = 0;
  for (guint i = 0; i < r->n_maneuvers; i++) {
    if (i)
      g_assert_cmpfloat (r->maneuvers[i].s, >=, r->maneuvers[i - 1].s);
    sum += r->maneuvers[i].length;
  }
  g_assert_cmpfloat (fabs (sum - r->length), <, 1);
  g_assert_nonnull (r->via);
  g_assert_true (strstr (r->via, "Straße des 17. Juni") != NULL);
  g_assert_cmpstr (navi_route_street_at (r, r->maneuvers[2].s + 10), ==, "Fasanenstraße");
  g_assert_cmpfloat (fabs (navi_route_time_left (r, 0) - r->time), <, 5);
  g_assert_cmpfloat (navi_route_time_left (r, r->length), <, 1);

  g_autoptr (GError) error = NULL;
  GPtrArray *none = navi_route_parse ("{\"error_code\":171,\"error\":\"No suitable edges near location\"}", -1, &error);
  g_assert_null (none);
  g_assert_error (error, NAVI_ROUTE_ERROR, NAVI_ROUTE_ERROR_NO_ROAD);
}

/* the route was asked with "turn_lanes", to a point off the road on its right: the lanes up to the turns, and the
 * destination's side said in its last metres */
static void
test_lanes_and_side (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  NaviRoute *r = routes->pdata[0];
  g_assert_cmpuint (r->n_maneuvers, ==, 10);
  /* no lanes in the map, or none to take: nothing */
  g_assert_null (r->maneuvers[1].lanes);
  g_assert_cmpuint (r->maneuvers[1].n_lanes, ==, 0);
  /* Fasanenstraße: one lane left, one straight on, two straight on or right; the right two to take */
  const NaviManeuver *m = &r->maneuvers[2];
  g_assert_cmpstr (m->street, ==, "Fasanenstraße");
  g_assert_cmpuint (m->n_lanes, ==, 4);
  g_assert_cmpuint (m->lanes[0].directions, ==, NAVI_LANE_LEFT);
  g_assert_cmpuint (m->lanes[0].active, ==, 0);
  g_assert_cmpuint (m->lanes[2].directions, ==, NAVI_LANE_THROUGH | NAVI_LANE_RIGHT);
  g_assert_cmpuint (m->lanes[2].active, ==, NAVI_LANE_RIGHT);
  g_assert_cmpuint (m->lanes[3].active, ==, NAVI_LANE_RIGHT);
  /* the right turn onto Straße des 17. Juni from the rightmost lane */
  g_assert_cmpuint (r->maneuvers[4].n_lanes, ==, 2);
  g_assert_cmpuint (r->maneuvers[4].lanes[1].active, ==, NAVI_LANE_RIGHT);
  g_assert_cmpint (r->maneuvers[9].type, ==, NAVI_TURN_DESTINATION_RIGHT);

  /* driven at 10 m/s: the side is said once, in the instruction's metres before the end */
  g_autoptr (NaviGuidance) g = navi_guidance_new (r);
  gint64 t = 1000000;
  guint hint = 0, said = 0;
  double said_at = -1;
  for (double s = 0; s <= r->length + 20; s += 10, t += 1000000) {
    double lat, lng;
    navi_path_point_at (r->points, r->n_points, MIN (s, r->length), &lat, &lng, &hint);
    double heading = navi_path_heading_at (r->points, r->n_points, MIN (s, r->length), 10);
    const NaviProgress *p = navi_guidance_update (g, lat, lng, 5, 10, heading, t);
    char *words;
    while ((words = navi_guidance_take_prompt (g, 10))) {
      if (!strcmp (words, "Your destination is on the right.")) {
        said++;
        said_at = p->to_next;
      }
      g_free (words);
    }
  }
  g_assert_cmpuint (said, ==, 1);
  g_assert_cmpfloat (said_at, <=, navi_guidance_pre_distance (10));
  g_assert_cmpfloat (navi_guidance_pre_distance (10), ==, 60);
  g_assert_cmpfloat (navi_guidance_pre_distance (3), ==, 50);
}

/* drives the route at 10 m/s with a fix a second, `drift` metres to the side from `drift_from` on */
static void
test_guidance (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  NaviRoute *r = routes->pdata[0];
  g_autoptr (NaviGuidance) g = navi_guidance_new (r);
  g_autoptr (GPtrArray) prompts = g_ptr_array_new_with_free_func (g_free);
  gint64 t = 1000000;
  guint hint = 0;
  gboolean arrived = FALSE;
  guint last_next = 0;
  /* what the app would have made into sound ahead, after the fix before: every prompt is among it */
  g_autoptr (GHashTable) foreseen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  guint unforeseen = 0;
  for (double s = 0; s <= r->length + 20; s += 10, t += 1000000) {
    g_auto (GStrv) upcoming = navi_guidance_upcoming_prompts (g, 10);
    for (guint i = 0; upcoming[i]; i++)
      g_hash_table_add (foreseen, g_strdup (upcoming[i]));
    double lat, lng;
    navi_path_point_at (r->points, r->n_points, MIN (s, r->length), &lat, &lng, &hint);
    double heading = navi_path_heading_at (r->points, r->n_points, MIN (s, r->length), 10);
    const NaviProgress *p = navi_guidance_update (g, lat, lng, 5, 10, heading, t);
    g_assert_true (p->on_route);
    g_assert_false (p->off_route);
    g_assert_cmpfloat (fabs (p->s - MIN (s, r->length)), <, 2);
    g_assert_cmpuint (p->next, >=, last_next);
    last_next = p->next;
    char *words;
    while ((words = navi_guidance_take_prompt (g, 10))) {
      if (!g_hash_table_contains (foreseen, words) && !p->arrived) {
        g_test_message ("not made ahead: %s", words);
        unforeseen++;
      }
      g_ptr_array_add (prompts, words);
    }
    if (p->arrived)
      arrived = TRUE;
  }
  g_assert_true (arrived);
  g_assert_cmpuint (unforeseen, ==, 0);
  /* the start, each turn's instruction, the arrival: each once */
  g_assert_cmpuint (prompts->len, >=, 6);
  g_assert_cmpstr (prompts->pdata[0], ==, "Drive southwest on Hardenbergplatz. Then Turn right onto Hardenbergstraße.");
  guint mitte = 0;
  for (guint i = 0; i < prompts->len; i++)
    if (strstr (prompts->pdata[i], "toward Mitte"))
      mitte++;
  g_assert_cmpuint (mitte, ==, 2); /* the alert 400 m before it, then the instruction */
  gboolean alert = FALSE;
  for (guint i = 0; i < prompts->len; i++)
    if (g_str_has_prefix (prompts->pdata[i], "In 400 meters, turn right toward Mitte"))
      alert = TRUE;
  g_assert_true (alert);
  /* the destination is off the road on the right: the side is the last word */
  g_assert_cmpstr (prompts->pdata[prompts->len - 1], ==, "Your destination is on the right.");
}

/* a drive at `speed` (m/s, a fix a second), the prompts made ahead at `ahead_speed`: how many said were not made */
static guint
drive_unforeseen (NaviRoute *r, double ahead_speed, double speed)
{
  g_autoptr (NaviGuidance) g = navi_guidance_new (r);
  g_autoptr (GHashTable) foreseen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  guint hint = 0, unforeseen = 0;
  gint64 t = 1000000;
  for (double s = 0; s <= r->length + 20; s += speed, t += 1000000) {
    g_auto (GStrv) upcoming = navi_guidance_upcoming_prompts (g, ahead_speed);
    for (guint i = 0; upcoming[i]; i++)
      g_hash_table_add (foreseen, g_strdup (upcoming[i]));
    double lat, lng;
    navi_path_point_at (r->points, r->n_points, MIN (s, r->length), &lat, &lng, &hint);
    double heading = navi_path_heading_at (r->points, r->n_points, MIN (s, r->length), 10);
    const NaviProgress *p = navi_guidance_update (g, lat, lng, 5, speed, heading, t);
    char *words;
    while ((words = navi_guidance_take_prompt (g, speed))) {
      if (!g_hash_table_contains (foreseen, words) && !p->arrived) {
        g_test_message ("not made ahead at %.1f m/s (%.1f): %s", speed, ahead_speed, words);
        unforeseen++;
      }
      g_free (words);
    }
  }
  return unforeseen;
}

static void
test_upcoming (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  NaviRoute *r = routes->pdata[0];
  /* at a speed's own bands, and with the speed a little different when the prompt comes, over a band's edge */
  g_assert_cmpuint (drive_unforeseen (r, 10, 10), ==, 0);
  g_assert_cmpuint (drive_unforeseen (r, 14.5, 15.5), ==, 0);
  g_assert_cmpuint (drive_unforeseen (r, 16, 14), ==, 0);
  g_assert_cmpuint (drive_unforeseen (r, 24, 26), ==, 0);
}

static void
test_off_route (void)
{
  g_autoptr (GPtrArray) routes = load_routes ();
  NaviRoute *r = routes->pdata[0];
  g_autoptr (NaviGuidance) g = navi_guidance_new (r);
  gint64 t = 0;
  guint hint = 0;
  const NaviProgress *p = NULL;
  /* on the route for 300 m */
  for (double s = 0; s < 300; s += 10, t += 1000000) {
    double lat, lng;
    navi_path_point_at (r->points, r->n_points, s, &lat, &lng, &hint);
    p = navi_guidance_update (g, lat, lng, 5, 10, -1, t);
  }
  g_assert_false (p->off_route);
  /* then 120 m off to one side: one fix is noise, three over three seconds is off the route */
  double lat, lng, olat, olng;
  navi_path_point_at (r->points, r->n_points, 310, &lat, &lng, &hint);
  double b = navi_path_heading_at (r->points, r->n_points, 310, 10);
  navi_geo_offset (lat, lng, b + 90, 120, &olat, &olng);
  p = navi_guidance_update (g, olat, olng, 5, 10, -1, t += 1000000);
  g_assert_false (p->on_route);
  g_assert_false (p->off_route);
  p = navi_guidance_update (g, olat, olng, 5, 10, -1, t += 1000000);
  g_assert_false (p->off_route);
  p = navi_guidance_update (g, olat, olng, 5, 10, -1, t += 1000000);
  p = navi_guidance_update (g, olat, olng, 5, 10, -1, t += 1000000);
  g_assert_true (p->off_route);
  /* a bad fix (300 m accuracy) 120 m off is still on it */
  g_autoptr (NaviGuidance) g2 = navi_guidance_new (r);
  p = navi_guidance_update (g2, olat, olng, 300, 10, -1, 0);
  g_assert_true (p->on_route);
}

static void
test_alert_text (void)
{
  char *s = navi_guidance_alert_text ("de-DE", 410, "Rechts auf Hardenbergstraße abbiegen.");
  g_assert_cmpstr (s, ==, "In 400 Metern: Rechts auf Hardenbergstraße abbiegen.");
  g_free (s);
  s = navi_guidance_alert_text ("de-DE", 1480, "Ausfahrt nehmen.");
  g_assert_cmpstr (s, ==, "In 1,5 Kilometern: Ausfahrt nehmen.");
  g_free (s);
  s = navi_guidance_alert_text ("en-US", 1000, "Turn right.");
  g_assert_cmpstr (s, ==, "In 1 kilometer, turn right.");
  g_free (s);
  /* the other languages Navi speaks: their words for the distance, the instruction after it in lower case */
  s = navi_guidance_alert_text ("fr-FR", 410, "Tournez à droite sur Rue de Rivoli.");
  g_assert_cmpstr (s, ==, "Dans 400 mètres, tournez à droite sur Rue de Rivoli.");
  g_free (s);
  s = navi_guidance_alert_text ("fr-FR", 1480, "Prenez la sortie.");
  g_assert_cmpstr (s, ==, "Dans 1,5 kilomètre, prenez la sortie.");
  g_free (s);
  s = navi_guidance_alert_text ("it-IT", 1000, "Svolta a sinistra.");
  g_assert_cmpstr (s, ==, "Tra 1 chilometro, svolta a sinistra.");
  g_free (s);
  s = navi_guidance_alert_text ("es-ES", 2020, "Gire a la izquierda.");
  g_assert_cmpstr (s, ==, "En 2 kilómetros, gire a la izquierda.");
  g_free (s);
  s = navi_guidance_alert_text ("ru-RU", 390, "Поверните направо.");
  g_assert_cmpstr (s, ==, "Через 400 метров поверните направо.");
  g_free (s);
  s = navi_guidance_alert_text ("ru-RU", 2100, "Поверните налево.");
  g_assert_cmpstr (s, ==, "Через 2 километра поверните налево.");
  g_free (s);
  s = navi_guidance_alert_text ("ru-RU", 1000, "Держитесь правее.");
  g_assert_cmpstr (s, ==, "Через 1 километр держитесь правее.");
  g_free (s);
  s = navi_guidance_alert_text ("ru-RU", 5100, "Съезд.");
  g_assert_cmpstr (s, ==, "Через 5 километров съезд.");
  g_free (s);
  /* a language Navi does not speak: English */
  s = navi_guidance_alert_text ("pl-PL", 200, "Turn left.");
  g_assert_cmpstr (s, ==, "In 200 meters, turn left.");
  g_free (s);
}

static void
test_spoken_language (void)
{
  /* Navi's own words in the voice's language, English for any other */
  g_assert_cmpstr (navi_guidance_saying (NAVI_SAY_SPEED_CAMERA, "de-DE"), ==, "Blitzer voraus.");
  g_assert_cmpstr (navi_guidance_saying (NAVI_SAY_ARRIVED, "fr"), ==, "Vous êtes arrivé à destination.");
  g_assert_cmpstr (navi_guidance_saying (NAVI_SAY_DANGER_ZONE, "ru-RU"), ==, "Впереди опасный участок.");
  g_assert_cmpstr (navi_guidance_saying (NAVI_SAY_STOP_REACHED, "nl-NL"), ==, "You have reached your stop.");
  for (NaviSaying w = NAVI_SAY_ARRIVED; w <= NAVI_SAY_DANGER_ZONE; w++)
    for (guint i = 0; navi_spoken_language_code (i); i++)
      g_assert_nonnull (navi_guidance_saying (w, navi_spoken_language_code (i)));
  /* the six, each with Valhalla's tag once chosen */
  static const char *const tags[] = { "en-US", "de-DE", "fr-FR", "it-IT", "es-ES", "ru-RU" };
  guint n = 0;
  for (const char *code; (code = navi_spoken_language_code (n)); n++) {
    navi_route_set_language (code);
    g_assert_cmpstr (navi_route_spoken_code (), ==, code);
    if (n > 0) /* English may be British, as the system's is */
      g_assert_cmpstr (navi_route_language (), ==, tags[n]);
  }
  g_assert_cmpuint (n, ==, 6);
  g_assert_cmpstr (navi_spoken_language_name ("ru"), ==, "Русский");
  g_assert_null (navi_spoken_language_name ("pl"));
  /* none chosen, or one Navi does not speak: the system's (the tests' LANGUAGE is en_US) */
  navi_route_set_language ("pl");
  g_assert_cmpstr (navi_route_spoken_code (), ==, "en");
  navi_route_set_language (NULL);
  g_assert_cmpstr (navi_route_language (), ==, "en-US");
}

/* ---- a vector tile made by hand ---- */

static void
put_varint (GByteArray *b, guint64 v)
{
  while (v >= 0x80) {
    guint8 c = (v & 0x7f) | 0x80;
    g_byte_array_append (b, &c, 1);
    v >>= 7;
  }
  guint8 c = v;
  g_byte_array_append (b, &c, 1);
}

static void
put_bytes (GByteArray *b, guint field, const guint8 *data, gsize n)
{
  put_varint (b, (field << 3) | 2);
  put_varint (b, n);
  g_byte_array_append (b, data, n);
}

static guint
zz (int v)
{
  return (guint) ((v << 1) ^ (v >> 31));
}

typedef struct {
  guint count;
  gboolean saw_street, saw_house;
} Seen;

static void
on_feature (const char *layer, const NaviMvtFeature *f, gpointer data)
{
  Seen *seen = data;
  seen->count++;
  if (!strcmp (layer, "transportation_name")) {
    g_assert_cmpstr (navi_mvt_feature_get (f, "name"), ==, "Rathausstraße");
    g_assert_cmpint (navi_mvt_feature_type (f), ==, NAVI_MVT_LINE);
    guint n, n_parts;
    const guint *parts;
    const int *pts = navi_mvt_feature_points (f, &n, &parts, &n_parts);
    g_assert_cmpuint (n, ==, 2);
    g_assert_cmpuint (n_parts, ==, 1);
    g_assert_cmpint (pts[0], ==, 100);
    g_assert_cmpint (pts[1], ==, 200);
    g_assert_cmpint (pts[2], ==, 300);
    g_assert_cmpint (pts[3], ==, 150);
    seen->saw_street = TRUE;
  }
  if (!strcmp (layer, "housenumber")) {
    g_assert_cmpstr (navi_mvt_feature_get (f, "housenumber"), ==, "5");
    seen->saw_house = TRUE;
  }
}

static GByteArray *
make_layer (const char *name, const char *key, const char *value, int type, const guint *geom, guint n_geom)
{
  GByteArray *layer = g_byte_array_new ();
  put_bytes (layer, 1, (const guint8 *) name, strlen (name));
  GByteArray *feat = g_byte_array_new ();
  guint8 tags[] = { 0, 0 };
  put_bytes (feat, 2, tags, 2);
  put_varint (feat, (3 << 3) | 0);
  put_varint (feat, type);
  GByteArray *g = g_byte_array_new ();
  for (guint i = 0; i < n_geom; i++)
    put_varint (g, geom[i]);
  put_bytes (feat, 4, g->data, g->len);
  put_bytes (layer, 2, feat->data, feat->len);
  put_bytes (layer, 3, (const guint8 *) key, strlen (key));
  GByteArray *val = g_byte_array_new ();
  put_bytes (val, 1, (const guint8 *) value, strlen (value));
  put_bytes (layer, 4, val->data, val->len);
  put_varint (layer, (5 << 3) | 0);
  put_varint (layer, 4096);
  g_byte_array_unref (feat);
  g_byte_array_unref (g);
  g_byte_array_unref (val);
  return layer;
}

static void
test_mvt (void)
{
  /* a line from (100, 200) to (300, 150), and a point at (120, 210) */
  guint line[] = { (1 << 3) | 1, zz (100), zz (200), (1 << 3) | 2, zz (200), zz (-50) };
  guint point[] = { (1 << 3) | 1, zz (120), zz (210) };
  g_autoptr (GByteArray) tile = g_byte_array_new ();
  g_autoptr (GByteArray) l1 = make_layer ("transportation_name", "name", "Rathausstraße", 2, line, 6);
  g_autoptr (GByteArray) l2 = make_layer ("housenumber", "housenumber", "5", 1, point, 3);
  g_autoptr (GByteArray) l3 = make_layer ("building", "colour", "#fff", 1, point, 3);
  put_bytes (tile, 3, l1->data, l1->len);
  put_bytes (tile, 3, l2->data, l2->len);
  put_bytes (tile, 3, l3->data, l3->len);
  static const char *const layers[] = { "transportation_name", "housenumber", NULL };
  Seen seen = { 0 };
  g_assert_true (navi_mvt_read (tile->data, tile->len, layers, on_feature, &seen));
  g_assert_cmpuint (seen.count, ==, 2); /* the building layer was not asked for */
  g_assert_true (seen.saw_street && seen.saw_house);
  /* garbage is no tile */
  guint8 junk[] = { 0xff, 0xff, 0xff };
  g_assert_false (navi_mvt_read (junk, sizeof junk, NULL, on_feature, &seen));

  int x, y;
  navi_mvt_tile_at (14, 52.5186, 13.4083, &x, &y);
  g_assert_cmpint (x, ==, 8802);
  g_assert_cmpint (y, ==, 5373);
  double lat, lng;
  navi_mvt_to_lat_lng (14, x, y, 4096, 2048, 2048, &lat, &lng);
  g_assert_cmpfloat (fabs (lat - 52.5186), <, 0.02);
  g_assert_cmpfloat (fabs (lng - 13.4083), <, 0.02);
}

static void
test_fold (void)
{
  char *f = navi_search_fold ("Rathausstraße 15");
  g_assert_cmpstr (f, ==, "rathausstrasse 15");
  g_free (f);
  f = navi_search_fold ("Rathausstr. 15");
  g_assert_cmpstr (f, ==, "rathausstrasse 15");
  g_free (f);
  f = navi_search_fold ("  Café  Müller-Lüdenscheidt ");
  g_assert_cmpstr (f, ==, "cafe muller ludenscheidt");
  g_free (f);
}

static void
test_photon (void)
{
  const char *json =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.4128,52.5389]},"
    "\"properties\":{\"osm_key\":\"amenity\",\"osm_value\":\"theatre\",\"type\":\"house\",\"name\":\"Kulturbrauerei\","
    "\"street\":\"Schönhauser Allee\",\"housenumber\":\"36\",\"postcode\":\"10435\",\"city\":\"Berlin\","
    "\"district\":\"Prenzlauer Berg\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.4083,52.5186]},"
    "\"properties\":{\"osm_key\":\"building\",\"osm_value\":\"yes\",\"type\":\"house\",\"street\":\"Rathausstraße\","
    "\"housenumber\":\"15\",\"postcode\":\"10178\",\"city\":\"Berlin\",\"district\":\"Mitte\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.407,52.518]},"
    "\"properties\":{\"osm_key\":\"highway\",\"osm_value\":\"residential\",\"type\":\"street\","
    "\"name\":\"Rathausstraße\",\"city\":\"Berlin\",\"district\":\"Mitte\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.408,52.519]},"
    "\"properties\":{\"osm_key\":\"highway\",\"osm_value\":\"residential\",\"type\":\"street\","
    "\"name\":\"Rathausstraße\",\"city\":\"Berlin\",\"district\":\"Mitte\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.4,52.5]},"
    "\"properties\":{\"osm_key\":\"place\",\"osm_value\":\"city\",\"type\":\"city\",\"name\":\"Berlin\","
    "\"state\":\"Berlin\",\"country\":\"Deutschland\"}}]}";
  g_autoptr (GError) error = NULL;
  g_autoptr (GPtrArray) places = navi_search_photon_parse (json, -1, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (places->len, ==, 4); /* the street's second way is the same street */
  NaviPlace *p = places->pdata[0];
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_POI);
  g_assert_cmpstr (p->name, ==, "Kulturbrauerei");
  g_assert_cmpstr (p->detail, ==, "Schönhauser Allee 36, Prenzlauer Berg, Berlin");
  g_assert_cmpstr (p->category, ==, "theatre");
  g_assert_cmpfloat (fabs (p->lat - 52.5389), <, 1e-9);
  p = places->pdata[1];
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_ADDRESS);
  g_assert_cmpstr (p->name, ==, "Rathausstraße 15");
  g_assert_cmpstr (p->detail, ==, "Mitte, 10178 Berlin");
  p = places->pdata[2];
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_STREET);
  g_assert_cmpstr (p->detail, ==, "Mitte, Berlin");
  p = places->pdata[3];
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_LOCALITY);
  g_assert_cmpstr (p->detail, ==, "Berlin");
  GPtrArray *bad = navi_search_photon_parse ("{\"message\":\"missing q\"}", -1, &error);
  g_assert_null (bad);
  g_clear_error (&error);

  /* "Paris" typed far from it: the city first, the rest as Photon had them */
  const char *paris =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[11.55,48.14]},"
    "\"properties\":{\"osm_key\":\"highway\",\"osm_value\":\"residential\",\"type\":\"street\","
    "\"name\":\"Pariser Straße\",\"city\":\"München\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[11.56,48.13]},"
    "\"properties\":{\"osm_key\":\"shop\",\"osm_value\":\"shoes\",\"type\":\"house\",\"name\":\"Paris\","
    "\"city\":\"München\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[2.3488,48.8534]},"
    "\"properties\":{\"osm_key\":\"place\",\"osm_value\":\"city\",\"type\":\"city\",\"name\":\"Paris\","
    "\"state\":\"Île-de-France\",\"country\":\"France\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[-95.55,33.66]},"
    "\"properties\":{\"osm_key\":\"place\",\"osm_value\":\"town\",\"type\":\"city\",\"name\":\"Paris\","
    "\"state\":\"Texas\",\"country\":\"United States\"}}]}";
  g_autoptr (GPtrArray) found = navi_search_photon_parse (paris, -1, &error);
  g_assert_no_error (error);
  navi_search_photon_rank (found, " paris ");
  g_assert_cmpuint (found->len, ==, 4);
  g_assert_cmpstr (((NaviPlace *) found->pdata[0])->detail, ==, "Île-de-France");
  g_assert_cmpstr (((NaviPlace *) found->pdata[1])->detail, ==, "Texas");
  g_assert_cmpstr (((NaviPlace *) found->pdata[2])->name, ==, "Pariser Straße");
  g_assert_cmpint (((NaviPlace *) found->pdata[3])->kind, ==, NAVI_PLACE_POI);
  /* no settlement of that name: Photon's order stands */
  navi_search_photon_rank (found, "Pariser");
  g_assert_cmpstr (((NaviPlace *) found->pdata[0])->detail, ==, "Île-de-France");
  /* Photon's index has Russia, Navi does not: its places are not in the answer, none left is no answer */
  const char *moskau =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[37.6175,55.7504]},"
    "\"properties\":{\"osm_key\":\"place\",\"osm_value\":\"city\",\"type\":\"city\",\"name\":\"Москва\","
    "\"countrycode\":\"RU\",\"country\":\"Россия\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.40,52.52]},"
    "\"properties\":{\"osm_key\":\"highway\",\"osm_value\":\"residential\",\"type\":\"street\","
    "\"name\":\"Moskauer Straße\",\"countrycode\":\"DE\",\"city\":\"Berlin\"}}]}";
  g_autoptr (GPtrArray) moscow = navi_search_photon_parse (moskau, -1, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (moscow->len, ==, 1);
  g_assert_cmpstr (((NaviPlace *) moscow->pdata[0])->name, ==, "Moskauer Straße");
  const char *only =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[30.3141,59.9386]},"
    "\"properties\":{\"osm_key\":\"place\",\"osm_value\":\"city\",\"type\":\"city\","
    "\"name\":\"Санкт-Петербург\",\"countrycode\":\"RU\"}}]}";
  g_autoptr (GPtrArray) none = navi_search_photon_parse (only, -1, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (none->len, ==, 0);
}

static void
test_sun (void)
{
  /* Berlin, 2026-06-21: noon high (about 61 degrees at 11:10 UTC), midnight below */
  GDateTime *noon = g_date_time_new_utc (2026, 6, 21, 11, 10, 0);
  GDateTime *midnight = g_date_time_new_utc (2026, 6, 21, 23, 0, 0);
  double e = navi_sun_elevation (52.52, 13.40, g_date_time_to_unix (noon));
  g_assert_cmpfloat (fabs (e - 61), <, 1);
  g_assert_false (navi_sun_is_night (52.52, 13.40, g_date_time_to_unix (noon)));
  g_assert_true (navi_sun_is_night (52.52, 13.40, g_date_time_to_unix (midnight)));
  /* 2026-11-22: sunset in Berlin about 15:59 CET (14:59 UTC) */
  GDateTime *before = g_date_time_new_utc (2026, 11, 22, 14, 50, 0);
  GDateTime *after = g_date_time_new_utc (2026, 11, 22, 15, 8, 0);
  g_assert_false (navi_sun_is_night (52.52, 13.40, g_date_time_to_unix (before)));
  g_assert_true (navi_sun_is_night (52.52, 13.40, g_date_time_to_unix (after)));
  g_date_time_unref (noon);
  g_date_time_unref (midnight);
  g_date_time_unref (before);
  g_date_time_unref (after);
}

/* the map's poi classes and Photon's OSM tags land in the same groups, which the chips find */
static void
test_poi_groups (void)
{
  g_assert_cmpstr (navi_poi_group ("fuel", "fuel"), ==, "fuel");
  g_assert_cmpstr (navi_poi_group ("fuel", "charging_station"), ==, "charging");
  g_assert_cmpstr (navi_poi_group ("amenity", "fuel"), ==, "fuel");
  g_assert_cmpstr (navi_poi_group ("amenity", "charging_station"), ==, "charging");
  g_assert_cmpstr (navi_poi_group ("lodging", "guest_house"), ==, "hotel");
  g_assert_cmpstr (navi_poi_group ("tourism", "hotel"), ==, "hotel");
  g_assert_cmpstr (navi_poi_group ("grocery", "supermarket"), ==, "grocery");
  g_assert_cmpstr (navi_poi_group ("shop", "supermarket"), ==, "grocery");
  g_assert_null (navi_poi_group ("grocery", "deli"));
  g_assert_null (navi_poi_group ("bollard", "bollard"));
  g_assert_true (navi_poi_in_category (NAVI_CATEGORY_FOOD, "fast_food"));
  g_assert_true (navi_poi_in_category (NAVI_CATEGORY_ATM, "bank"));
  g_assert_false (navi_poi_in_category (NAVI_CATEGORY_FUEL, "charging"));
  g_assert_cmpstr (navi_poi_photon_categories (NAVI_CATEGORY_FUEL), ==, "osm.amenity.fuel");
  g_assert_null (navi_poi_photon_categories (NAVI_CATEGORY_NONE));
  /* every group has a marker, every chip a Photon category */
  guint n;
  const NaviPoiKind *kinds = navi_poi_kinds (&n);
  for (guint i = 0; i < n; i++) {
    g_assert_true (navi_poi_kind (kinds[i].group) == &kinds[i]);
    g_assert_nonnull (navi_poi_photon_categories (kinds[i].category));
  }
  /* Photon's fuel station is a "fuel" */
  const char *json = "{\"type\":\"FeatureCollection\",\"features\":[{\"type\":\"Feature\",\"geometry\":"
                     "{\"type\":\"Point\",\"coordinates\":[13.33,52.5]},\"properties\":{\"osm_key\":\"amenity\","
                     "\"osm_value\":\"fuel\",\"type\":\"house\",\"name\":\"Aral\",\"street\":\"Kantstra\u00dfe\"}}]}";
  g_autoptr (GPtrArray) places = navi_search_photon_parse (json, -1, NULL);
  g_assert_cmpuint (places->len, ==, 1);
  NaviPlace *p = places->pdata[0];
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_POI);
  g_assert_cmpstr (p->category, ==, "fuel");
}

/* the compass's arithmetic: the screen's turn, the heading across north, and when the compass turns the arrow */
static void
test_compass (void)
{
  g_assert_cmpint (navi_compass_screen_turn (FALSE, "normal"), ==, 0);
  g_assert_cmpint (navi_compass_screen_turn (FALSE, "bottom-up"), ==, 0);
  g_assert_cmpint (navi_compass_screen_turn (FALSE, NULL), ==, 0);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, "right-up"), ==, 90);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, "left-up"), ==, 270);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, "normal"), ==, 0);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, "bottom-up"), ==, 180);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, "undefined"), ==, -1);
  g_assert_cmpint (navi_compass_screen_turn (TRUE, NULL), ==, -1);

  /* the device's top at 24.9: its right edge (right-up) at 114.9, its left edge (left-up) at 294.9 */
  g_assert_cmpfloat_with_epsilon (navi_compass_screen_heading (24.9, 0), 24.9, 1e-9);
  g_assert_cmpfloat_with_epsilon (navi_compass_screen_heading (24.9, 90), 114.9, 1e-9);
  g_assert_cmpfloat_with_epsilon (navi_compass_screen_heading (24.9, 270), 294.9, 1e-9);
  g_assert_cmpfloat_with_epsilon (navi_compass_screen_heading (350, 90), 80, 1e-9);
  g_assert_cmpfloat_with_epsilon (navi_compass_screen_heading (360, 0), 0, 1e-9);

  double h = -1;
  /* moving: GPS's course, the compass aside */
  g_assert_cmpint (navi_heading_pick (12, 87, 1.5, TRUE, 10, &h), ==, NAVI_HEADING_COURSE);
  g_assert_cmpfloat (h, ==, 87);
  /* standing or creeping: the compass */
  g_assert_cmpint (navi_heading_pick (0, -1, 1.5, TRUE, 10, &h), ==, NAVI_HEADING_COMPASS);
  g_assert_cmpfloat (h, ==, 10);
  g_assert_cmpint (navi_heading_pick (1.2, 200, 1.5, TRUE, 10, &h), ==, NAVI_HEADING_COMPASS);
  g_assert_cmpfloat (h, ==, 10);
  /* moving without a course (GeoClue had none): the compass */
  g_assert_cmpint (navi_heading_pick (8, -1, 1.5, TRUE, 10, &h), ==, NAVI_HEADING_COMPASS);
  /* neither */
  g_assert_cmpint (navi_heading_pick (0, -1, 1.5, FALSE, 0, &h), ==, NAVI_HEADING_NONE);

  /* the arrow's turn toward the compass goes the short way across north */
  double rate = 0, a = 350;
  for (int i = 0; i < 120; i++)
    a = fmod (navi_smooth_angle (a, 10, &rate, 0.6, 1.0 / 60) + 360, 360);
  g_assert_cmpfloat (fabs (remainder (a - 10, 360)), <, 1);
}

/* ---- the compass's claims, against a stand-in iio-sensor-proxy on a bus of the test's own ---- */

static const char sensor_proxy_xml[] =
  "<node>"
  " <interface name='net.hadess.SensorProxy'>"
  "  <method name='ClaimAccelerometer'/><method name='ReleaseAccelerometer'/>"
  "  <property name='HasAccelerometer' type='b' access='read'/>"
  "  <property name='AccelerometerOrientation' type='s' access='read'/>"
  " </interface>"
  " <interface name='net.hadess.SensorProxy.Compass'>"
  "  <method name='ClaimCompass'/><method name='ReleaseCompass'/>"
  "  <property name='HasCompass' type='b' access='read'/>"
  "  <property name='CompassHeading' type='d' access='read'/>"
  " </interface>"
  "</node>";

typedef struct {
  gboolean has_compass;
  double   heading;
  int      gets;                 /* properties read (a proxy's GetAll reads each) */
  int      claims, releases;     /* ClaimCompass, ReleaseCompass */
} SensorStandIn;

static void
stand_in_call (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
               GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
  SensorStandIn *s = data;
  if (!strcmp (method, "ClaimCompass"))
    s->claims++;
  else if (!strcmp (method, "ReleaseCompass"))
    s->releases++;
  g_dbus_method_invocation_return_value (inv, NULL);
}

static GVariant *
stand_in_get (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *prop,
              GError **error, gpointer data)
{
  SensorStandIn *s = data;
  s->gets++;
  if (!strcmp (prop, "HasCompass"))
    return g_variant_new_boolean (s->has_compass);
  if (!strcmp (prop, "CompassHeading"))
    return g_variant_new_double (s->heading);
  if (!strcmp (prop, "HasAccelerometer"))
    return g_variant_new_boolean (FALSE);
  if (!strcmp (prop, "AccelerometerOrientation"))
    return g_variant_new_string ("undefined");
  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "no property %s", prop);
  return NULL;
}

static void
stand_in_changed (GDBusConnection *c, const char *path, const char *iface, const char *prop, GVariant *value)
{
  GVariantBuilder b;
  const char *none[] = { NULL };
  g_variant_builder_init (&b, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&b, "{sv}", prop, value);
  g_dbus_connection_emit_signal (c, NULL, path, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                 g_variant_new ("(sa{sv}^as)", iface, &b, none), NULL);
  g_dbus_connection_flush_sync (c, NULL, NULL);
}

/* runs the main loop until *count reaches `want` or `ms` pass; then on for `settle` ms */
static void
spin_until (const int *count, int want, int ms, int settle)
{
  gint64 end = g_get_monotonic_time () + ms * 1000;
  while ((!count || *count < want) && g_get_monotonic_time () < end)
    g_main_context_iteration (NULL, FALSE) || (g_usleep (1000), TRUE);
  end = g_get_monotonic_time () + settle * 1000;
  while (g_get_monotonic_time () < end)
    g_main_context_iteration (NULL, FALSE) || (g_usleep (1000), TRUE);
}

/* iio-sensor-proxy can take its name before a sensor behind a sensor hub is open: HasCompass is false when Navi
 * starts and turns true later. The claim follows it then (not only at the start), the heading comes, and the claim
 * goes back when Navi stops asking. */
static void
test_compass_late_sensor (void)
{
  g_autofree char *daemon = g_find_program_in_path ("dbus-daemon");
  if (!daemon) {
    g_test_skip ("no dbus-daemon");
    return;
  }
  g_autoptr (GTestDBus) bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (bus);
  /* the compass looks for iio-sensor-proxy on the system bus: here, the test's own */
  g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address (bus), TRUE);

  g_autoptr (GError) error = NULL;
  /* the compass's connection (the system bus singleton), held here so that the bus going away at the end does not
   * end the test's process */
  g_autoptr (GDBusConnection) sys = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  g_assert_no_error (error);
  g_dbus_connection_set_exit_on_close (sys, FALSE);
  g_autoptr (GDBusConnection) c = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (sensor_proxy_xml, &error);
  g_assert_no_error (error);
  SensorStandIn s = { .has_compass = FALSE, .heading = 24.9 };
  static const GDBusInterfaceVTable vtable = { stand_in_call, stand_in_get, NULL, { 0 } };
  guint ids[2];
  ids[0] = g_dbus_connection_register_object (c, "/net/hadess/SensorProxy", node->interfaces[0], &vtable, &s, NULL,
                                              &error);
  g_assert_no_error (error);
  ids[1] = g_dbus_connection_register_object (c, "/net/hadess/SensorProxy/Compass", node->interfaces[1], &vtable, &s,
                                              NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GVariant) owned = g_dbus_connection_call_sync (c, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                            "org.freedesktop.DBus", "RequestName",
                                                            g_variant_new ("(su)", "net.hadess.SensorProxy", 0),
                                                            G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                                                            &error);
  g_assert_no_error (error);

  NaviCompass *nc = navi_compass_new ();
  navi_compass_set_active (nc, TRUE);
  /* both proxies have read their properties (2 each); no compass yet, so no claim and no heading */
  spin_until (&s.gets, 4, 5000, 200);
  g_assert_cmpint (s.gets, >=, 4);
  g_assert_cmpint (s.claims, ==, 0);
  double h = -1;
  g_assert_false (navi_compass_get_heading (nc, &h));

  /* the sensor opens: HasCompass turns true, and the compass is claimed */
  s.has_compass = TRUE;
  stand_in_changed (c, "/net/hadess/SensorProxy/Compass", "net.hadess.SensorProxy.Compass", "HasCompass",
                    g_variant_new_boolean (TRUE));
  spin_until (&s.claims, 1, 5000, 100);
  g_assert_cmpint (s.claims, ==, 1);

  /* a reading after the claim is the heading (portrait: the device's top) */
  stand_in_changed (c, "/net/hadess/SensorProxy/Compass", "net.hadess.SensorProxy.Compass", "CompassHeading",
                    g_variant_new_double (24.9));
  spin_until (NULL, 0, 0, 300);
  g_assert_true (navi_compass_get_heading (nc, &h));
  g_assert_cmpfloat_with_epsilon (h, 24.9, 1e-9);
  /* another property's change neither claims again nor releases */
  stand_in_changed (c, "/net/hadess/SensorProxy/Compass", "net.hadess.SensorProxy.Compass", "CompassHeading",
                    g_variant_new_double (30.0));
  spin_until (NULL, 0, 0, 200);
  g_assert_cmpint (s.claims, ==, 1);
  g_assert_cmpint (s.releases, ==, 0);

  /* Navi stops asking: the claim goes back */
  navi_compass_set_active (nc, FALSE);
  spin_until (&s.releases, 1, 5000, 100);
  g_assert_cmpint (s.releases, ==, 1);

  g_object_unref (nc);
  spin_until (NULL, 0, 0, 100);
  g_dbus_connection_unregister_object (c, ids[0]);
  g_dbus_connection_unregister_object (c, ids[1]);
  g_clear_object (&c);
  g_dbus_connection_close_sync (sys, NULL, NULL);
  g_clear_object (&sys);
  g_test_dbus_down (bus);   /* also unsets DBUS_SYSTEM_BUS_ADDRESS */
}

/* Back (navi-back.h). While driving it asks "End navigation?", and a second Back over the question keeps the drive.
 * End navigation stops the drive, leaving Navi on the map: no answer quits. The other modes step back as they did,
 * the routes without a question. The unseen Back the shell's swipe presses shows in every mode but browsing, so a
 * swipe takes Navi home only while it browses. */
static void
test_back (void)
{
  static const NaviMode modes[] = { NAVI_MODE_BROWSE, NAVI_MODE_PLACE, NAVI_MODE_ROUTES, NAVI_MODE_DRIVE,
                                    NAVI_MODE_ARRIVED };
  NaviBackState s = { .mode = NAVI_MODE_DRIVE };

  /* driving: asked, whether the camera follows the car or was moved off it */
  g_assert_cmpstr (navi_back_name (navi_back_decide (&s)), ==, "ask-end");
  s.off_car = TRUE;
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_ASK_END);
  /* the question showing: Back is its Cancel, never a second question */
  s.dialog = TRUE;
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CANCEL_DIALOG);
  s = (NaviBackState) { .mode = NAVI_MODE_DRIVE, .dialog = TRUE, .search = TRUE };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CANCEL_DIALOG);
  /* the search over the drive closes first; the drive is asked about on the next Back */
  s = (NaviBackState) { .mode = NAVI_MODE_DRIVE, .search = TRUE };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CLOSE_SEARCH);

  /* the answer: Cancel, a tap outside or a second Back keep the drive; End navigation stops it (navi_stop_drive:
   * browsing, Navi still open) */
  g_assert_cmpint (navi_back_end_answered (NAVI_MODE_DRIVE, FALSE), ==, NAVI_BACK_NOTHING);
  g_assert_cmpint (navi_back_end_answered (NAVI_MODE_DRIVE, TRUE), ==, NAVI_BACK_END_DRIVE);
  /* arrived while the question showed: End still ends it; ended already (the arrival's own end): nothing more */
  g_assert_cmpint (navi_back_end_answered (NAVI_MODE_ARRIVED, TRUE), ==, NAVI_BACK_END_DRIVE);
  g_assert_cmpint (navi_back_end_answered (NAVI_MODE_ARRIVED, FALSE), ==, NAVI_BACK_NOTHING);
  g_assert_cmpint (navi_back_end_answered (NAVI_MODE_BROWSE, TRUE), ==, NAVI_BACK_NOTHING);

  /* not driving: a step back as before, nothing asked */
  s = (NaviBackState) { .mode = NAVI_MODE_BROWSE };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_NOTHING);
  s.off_car = TRUE;
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_RECENTER);
  s = (NaviBackState) { .mode = NAVI_MODE_PLACE };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CLOSE_PLACE);
  /* the routes: back to the destination's card, as the routes' own Back (no "Cancel the current route?") */
  s = (NaviBackState) { .mode = NAVI_MODE_ROUTES };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_TO_PLACE);
  s = (NaviBackState) { .mode = NAVI_MODE_ARRIVED };
  g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_END_DRIVE);
  /* a dialog over any of them is answered Cancel, the search closes */
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++) {
    s = (NaviBackState) { .mode = modes[i], .dialog = TRUE };
    g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CANCEL_DIALOG);
    s = (NaviBackState) { .mode = modes[i], .search = TRUE };
    g_assert_cmpint (navi_back_decide (&s), ==, NAVI_BACK_CLOSE_SEARCH);
  }

  /* only driving asks, and every answer is a step inside Navi */
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++)
    for (guint bits = 0; bits < 8; bits++) {
      s = (NaviBackState) { .mode = modes[i], .dialog = bits & 1, .search = (bits & 2) != 0,
                            .off_car = (bits & 4) != 0 };
      NaviBack b = navi_back_decide (&s);
      g_assert_cmpstr (navi_back_name (b), !=, "?");
      g_assert_true ((b == NAVI_BACK_ASK_END) == (modes[i] == NAVI_MODE_DRIVE && !s.dialog && !s.search));
    }

  /* the unseen Back: in every mode but browsing, where the shell's swipe is to take Navi home */
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++)
    g_assert_true (navi_back_button_shown (modes[i]) == (modes[i] != NAVI_MODE_BROWSE));
}

/* ---- a touch on the map (navi-tap.h) ---- */

/* MapLibre's answer to a query, as navi_map_query_features () gives it */
#define TAP_FEATURE(layer, lng, lat, props)                                                                          \
  "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[" #lng "," #lat "]},"                       \
  "\"properties\":{\"navi:layer\":\"" layer "\"," props "}}"
#define TAP_COLLECTION(features) "{\"type\":\"FeatureCollection\",\"features\":[" features "]}"

/* a map 360 px wide round (52.5300, 13.4100), a metre about a pixel: x east, y south */
static void
tap_project (double lat, double lng, double *x, double *y, gpointer data)
{
  *x = 180 + (lng - 13.41) * 68000;
  *y = 400 - (lat - 52.53) * 111000;
}

static NaviTap
tap_decide (NaviMode mode, guint presses, gboolean long_press, gboolean on_car, gboolean on_place)
{
  NaviTapState s = { .mode = mode, .presses = presses, .long_press = long_press, .on_car = on_car,
                     .on_place = on_place };
  return navi_tap_decide (&s);
}

/* a tap on a point of interest's marker or a place's label picks it, and opens its card */
static void
test_tap_poi (void)
{
  const char *fuel = TAP_COLLECTION (TAP_FEATURE ("poi", 13.4105, 52.5298, "\"class\":\"fuel\",\"subclass\":\"fuel\","
                                                  "\"name\":\"Aral\",\"name:latin\":\"Aral\",\"rank\":1"));
  g_autoptr (NaviPlace) p = navi_tap_pick (fuel, NULL, 214, 422, tap_project, NULL);
  g_assert_nonnull (p);
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_POI);
  g_assert_cmpstr (p->name, ==, "Aral");
  g_assert_cmpstr (p->category, ==, "fuel");
  g_assert_cmpfloat (fabs (p->lat - 52.5298), <, 1e-9);
  g_assert_cmpfloat (fabs (p->lng - 13.4105), <, 1e-9);
  g_assert_cmpint (tap_decide (NAVI_MODE_BROWSE, 1, FALSE, FALSE, TRUE), ==, NAVI_TAP_OPEN);
  /* a card open: another place's card instead */
  g_assert_cmpint (tap_decide (NAVI_MODE_PLACE, 1, FALSE, FALSE, TRUE), ==, NAVI_TAP_OPEN);

  /* within reach: the one drawn nearest the finger (the café, 10 px off, not the pharmacy 20 px off, though the
   * pharmacy's layer is on top), and its name in Latin letters as its label shows it */
  const char *near = TAP_COLLECTION (
    TAP_FEATURE ("poi", 13.41029412, 52.53, "\"class\":\"pharmacy\",\"subclass\":\"pharmacy\",\"name\":\"Apotheke\"")
    "," TAP_FEATURE ("poi", 13.41, 52.52990991, "\"class\":\"cafe\",\"subclass\":\"cafe\",\"name\":\"Кафе\","
                 "\"name:latin\":\"Kafe\""));
  g_clear_pointer (&p, navi_place_free);
  p = navi_tap_pick (NULL, near, 180, 400, tap_project, NULL);
  g_assert_cmpstr (p->name, ==, "Kafe");
  g_assert_cmpstr (p->category, ==, "cafe");
  /* what is drawn under the finger itself wins over a nearer one in reach */
  g_clear_pointer (&p, navi_place_free);
  p = navi_tap_pick (fuel, near, 180, 400, tap_project, NULL);
  g_assert_cmpstr (p->name, ==, "Aral");

  /* a place's label: the town, its class its kind, the name its label shows */
  const char *town = TAP_COLLECTION (
    TAP_FEATURE ("place", 13.4, 52.5, "\"class\":\"suburb\"") ","
    TAP_FEATURE ("place", 13.06, 52.4, "\"class\":\"town\",\"name\":\"Potsdam\",\"name:latin\":\"Potsdam\""));
  g_clear_pointer (&p, navi_place_free);
  p = navi_tap_pick (town, NULL, 0, 0, tap_project, NULL);
  g_assert_cmpint (p->kind, ==, NAVI_PLACE_LOCALITY);
  g_assert_cmpstr (p->name, ==, "Potsdam"); /* the nameless suburb's label is passed by */
  g_assert_cmpstr (p->category, ==, "town");
  /* its region, from a search for its name: the town of that name, not the nearer village */
  const char *photon =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.07,52.41]},\"properties\":"
    "{\"osm_key\":\"place\",\"osm_value\":\"village\",\"type\":\"city\",\"name\":\"Golm\",\"state\":\"Elsewhere\"}},"
    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[13.0645,52.4009]},\"properties\":"
    "{\"osm_key\":\"place\",\"osm_value\":\"city\",\"type\":\"city\",\"name\":\"Potsdam\",\"state\":\"Brandenburg\","
    "\"country\":\"Deutschland\"}}]}";
  g_autoptr (GPtrArray) found = navi_search_photon_parse (photon, -1, NULL);
  g_assert_cmpstr (navi_tap_locality_detail (p, found), ==, "Brandenburg");
  g_ptr_array_remove_index (found, 1);
  g_assert_cmpstr (navi_tap_locality_detail (p, found), ==, "Elsewhere"); /* else a place near it */

  /* an unnamed point of interest: no name, for the card to call it by its kind */
  g_clear_pointer (&p, navi_place_free);
  const char *toilets =
    TAP_COLLECTION (TAP_FEATURE ("poi", 13.41, 52.53, "\"class\":\"toilets\",\"subclass\":\"toilets\""));
  p = navi_tap_pick (toilets, NULL, 180, 400, tap_project, NULL);
  g_assert_null (p->name);
  g_assert_cmpstr (p->category, ==, "toilets");
  /* where it is, from what /reverse named there */
  g_autoptr (NaviPlace) address = navi_place_new (NAVI_PLACE_ADDRESS, "Rathausstraße 15", "Mitte, Berlin", 52.5, 13.4);
  g_autofree char *a = navi_tap_address (address);
  g_assert_cmpstr (a, ==, "Rathausstraße 15, Mitte, Berlin");
  g_autoptr (NaviPlace) poi = navi_place_new (NAVI_PLACE_POI, "Rotes Rathaus", "Mitte, Berlin", 52.5, 13.4);
  g_autofree char *b = navi_tap_address (poi);
  g_assert_cmpstr (b, ==, "Mitte, Berlin");
}

/* a tap on empty map: nothing under the finger, a card open closes; nothing else changes */
static void
test_tap_empty (void)
{
  const char *other = TAP_COLLECTION (TAP_FEATURE ("transportation_name", 13.41, 52.53, "\"name\":\"Kantstraße\""));
  g_assert_null (navi_tap_pick (NULL, NULL, 180, 400, tap_project, NULL));
  g_assert_null (navi_tap_pick (other, other, 180, 400, tap_project, NULL));
  g_assert_null (navi_tap_pick ("not json", "{\"features\": 3}", 180, 400, tap_project, NULL));
  g_assert_null (navi_tap_pick (TAP_COLLECTION ("{\"type\":\"Feature\",\"properties\":{\"navi:layer\":\"poi\"}}"),
                                NULL, 180, 400, tap_project, NULL));
  g_assert_cmpint (tap_decide (NAVI_MODE_PLACE, 1, FALSE, FALSE, FALSE), ==, NAVI_TAP_CLOSE);
  g_assert_cmpstr (navi_tap_name (NAVI_TAP_CLOSE), ==, "close");
  g_assert_cmpint (tap_decide (NAVI_MODE_BROWSE, 1, FALSE, FALSE, FALSE), ==, NAVI_TAP_NOTHING);
  /* a double tap's second is the map's zoom: the card stays */
  g_assert_cmpint (tap_decide (NAVI_MODE_PLACE, 2, FALSE, FALSE, FALSE), ==, NAVI_TAP_NOTHING);
  g_assert_cmpint (tap_decide (NAVI_MODE_PLACE, 2, FALSE, FALSE, TRUE), ==, NAVI_TAP_NOTHING);
  /* the routes' taps are theirs (another route), the drive's and the arrival's nobody's */
  g_assert_cmpint (tap_decide (NAVI_MODE_ROUTES, 1, FALSE, FALSE, FALSE), ==, NAVI_TAP_ROUTE);
  g_assert_cmpint (tap_decide (NAVI_MODE_DRIVE, 1, FALSE, TRUE, TRUE), ==, NAVI_TAP_NOTHING);
  g_assert_cmpint (tap_decide (NAVI_MODE_ARRIVED, 1, FALSE, FALSE, TRUE), ==, NAVI_TAP_NOTHING);
  /* the car's dot is over the places under it */
  g_assert_cmpint (tap_decide (NAVI_MODE_BROWSE, 1, FALSE, TRUE, TRUE), ==, NAVI_TAP_HERE);
  g_assert_cmpint (tap_decide (NAVI_MODE_PLACE, 1, FALSE, TRUE, FALSE), ==, NAVI_TAP_HERE);
  /* a tablet's window header took the touch */
  NaviTapState s = { .mode = NAVI_MODE_PLACE, .presses = 1, .owned = TRUE };
  g_assert_cmpint (navi_tap_decide (&s), ==, NAVI_TAP_NOTHING);
  for (NaviTap t = NAVI_TAP_NOTHING; t <= NAVI_TAP_ROUTE; t++)
    g_assert_cmpstr (navi_tap_name (t), !=, "?");
}

/* a long press drops a pin there: its coordinates, then the address there, the pin where it was pressed */
static void
test_tap_long_press (void)
{
  static const NaviMode modes[] = { NAVI_MODE_BROWSE, NAVI_MODE_PLACE, NAVI_MODE_ROUTES };
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++) {
    g_assert_cmpint (tap_decide (modes[i], 1, TRUE, FALSE, FALSE), ==, NAVI_TAP_PIN);
    g_assert_cmpint (tap_decide (modes[i], 1, TRUE, TRUE, TRUE), ==, NAVI_TAP_PIN); /* on a place too */
  }
  g_assert_cmpint (tap_decide (NAVI_MODE_DRIVE, 1, TRUE, FALSE, FALSE), ==, NAVI_TAP_NOTHING);
  g_assert_cmpint (tap_decide (NAVI_MODE_ARRIVED, 1, TRUE, FALSE, FALSE), ==, NAVI_TAP_NOTHING);
  NaviTapState s = { .mode = NAVI_MODE_BROWSE, .presses = 1, .long_press = TRUE, .owned = TRUE };
  g_assert_cmpint (navi_tap_decide (&s), ==, NAVI_TAP_NOTHING);

  g_autoptr (NaviPlace) pin = navi_tap_pin ("Dropped pin", 52.516301, 13.377702);
  g_assert_cmpint (pin->kind, ==, NAVI_PLACE_POINT);
  g_assert_cmpstr (pin->name, ==, "Dropped pin");
  /* the coordinates in a left-to-right isolate, latitude first in a Hebrew card too */
  g_assert_cmpstr (pin->detail, ==, "⁦52.51630, 13.37770⁩");
  g_autofree char *south_west = navi_tap_coordinates (-33.8568, -151.2153);
  g_assert_cmpstr (south_west, ==, "⁦-33.85680, -151.21530⁩");
  /* /reverse's address names it; the pin stays where it was pressed, not where the address is */
  g_autoptr (NaviPlace) found =
    navi_place_new (NAVI_PLACE_ADDRESS, "Pariser Platz 1", "Mitte, Berlin", 52.5161, 13.3790);
  g_autoptr (NaviPlace) named = navi_tap_named (pin, found);
  g_assert_cmpint (named->kind, ==, NAVI_PLACE_ADDRESS);
  g_assert_cmpstr (named->name, ==, "Pariser Platz 1");
  g_assert_cmpstr (named->detail, ==, "Mitte, Berlin");
  g_assert_cmpfloat (named->lat, ==, pin->lat);
  g_assert_cmpfloat (named->lng, ==, pin->lng);
  /* the nearest thing there a point of interest (Photon's house layer has them): its address names the pin */
  g_autoptr (NaviPlace) stone =
    navi_place_new (NAVI_PLACE_POI, "Klaus Juliusburger", "Holzmarktstraße, Mitte, Berlin", 52.5149, 13.4205);
  g_autoptr (NaviPlace) at_stone = navi_tap_named (pin, stone);
  g_assert_cmpint (at_stone->kind, ==, NAVI_PLACE_ADDRESS);
  g_assert_cmpstr (at_stone->name, ==, "Holzmarktstraße");
  g_assert_cmpstr (at_stone->detail, ==, "Mitte, Berlin");
  g_assert_null (at_stone->category);
  g_assert_cmpfloat (at_stone->lat, ==, pin->lat);
  g_autoptr (NaviPlace) shop = navi_place_new (NAVI_PLACE_POI, "Kiosk", "Mitte", 52.5149, 13.4205);
  g_autoptr (NaviPlace) at_shop = navi_tap_named (pin, shop);
  g_assert_cmpstr (at_shop->name, ==, "Mitte");
  g_assert_null (at_shop->detail);
  /* no address there: the pin keeps its coordinates */
  g_autoptr (NaviPlace) nameless = navi_place_new (NAVI_PLACE_POINT, "", NULL, 52.5, 13.4);
  g_assert_null (navi_tap_named (pin, nameless));
  g_assert_null (navi_tap_named (pin, NULL));
}

/* a stand-in routing server: POST /route keeps the request's body and answers with the saved route */
typedef struct {
  char *body;
  GMainLoop *loop;
  GPtrArray *routes;
} RouteServer;

static void
route_handler (SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query, gpointer data)
{
  RouteServer *rs = data;
  SoupMessageBody *body = soup_server_message_get_request_body (msg);
  g_free (rs->body);
  rs->body = g_strndup (body->data, body->length);
  g_autofree char *file = g_test_build_filename (G_TEST_DIST, "data", "route-zoo-potsdamer-platz.json", NULL);
  char *json;
  gsize len;
  g_assert_true (g_file_get_contents (file, &json, &len, NULL));
  soup_server_message_set_status (msg, 200, NULL);
  soup_server_message_set_response (msg, "application/json", SOUP_MEMORY_TAKE, json, len);
}

static void
routes_got (GObject *src, GAsyncResult *res, gpointer data)
{
  RouteServer *rs = data;
  g_autoptr (GError) error = NULL;
  rs->routes = navi_route_request_finish (res, &error);
  g_assert_no_error (error);
  g_main_loop_quit (rs->loop);
}

/* the body's locations: their (lat, lon) pairs */
static GArray *
body_locations (const char *body)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_assert_true (json_parser_load_from_data (parser, body, -1, NULL));
  JsonArray *l = json_object_get_array_member (json_node_get_object (json_parser_get_root (parser)), "locations");
  GArray *out = g_array_new (FALSE, FALSE, sizeof (double));
  for (guint i = 0; i < json_array_get_length (l); i++) {
    JsonObject *o = json_array_get_object_element (l, i);
    double ll[2] = { json_object_get_double_member (o, "lat"), json_object_get_double_member (o, "lon") };
    g_array_append_vals (out, ll, 2);
  }
  return out;
}

/* Navigate on a tapped place's card hands routing that place's own point: the request, and what reaches the server */
static void
test_tap_navigate (void)
{
  const char *fuel = TAP_COLLECTION (TAP_FEATURE ("poi", 13.4105, 52.5298, "\"class\":\"fuel\",\"subclass\":\"fuel\","
                                                  "\"name\":\"Aral\""));
  g_autoptr (NaviPlace) dest = navi_tap_pick (fuel, NULL, 214, 422, tap_project, NULL);
  /* its address came meanwhile: the card's place is still at the marker */
  dest->detail = g_strdup ("Kantstraße 1, Charlottenburg");
  NaviRouteRequest req = { .alternates = 2 };
  navi_tap_route_request (&req, 52.5070, 13.3320, 90, dest, NULL);
  g_assert_cmpfloat (req.from_lat, ==, 52.5070);
  g_assert_cmpfloat (req.from_lng, ==, 13.3320);
  g_assert_cmpfloat (req.from_heading, ==, 90);
  g_assert_cmpfloat (req.to_lat, ==, dest->lat);
  g_assert_cmpfloat (req.to_lng, ==, dest->lng);
  g_assert_false (req.have_via);
  g_assert_cmpuint (req.alternates, ==, 2); /* the caller's own fields stay */
  /* through a stop: the stop on the way */
  g_autoptr (NaviPlace) stop = navi_tap_pin ("Dropped pin", 52.52, 13.37);
  NaviRouteRequest via = { 0 };
  navi_tap_route_request (&via, 52.5070, 13.3320, -1, dest, stop);
  g_assert_true (via.have_via);
  g_assert_cmpfloat (via.via_lat, ==, 52.52);
  g_assert_cmpfloat (via.via_lng, ==, 13.37);

  /* and asked of a routing server (the stand-in): the last location it is sent is the place */
  RouteServer rs = { 0 };
  g_autoptr (SoupServer) server = soup_server_new (NULL, NULL);
  soup_server_add_handler (server, "/route", route_handler, &rs, NULL);
  g_autoptr (GError) error = NULL;
  g_assert_true (soup_server_listen_local (server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error));
  g_assert_no_error (error);
  GSList *uris = soup_server_get_uris (server);
  g_autofree char *url = g_uri_to_string (uris->data);
  g_slist_free_full (uris, (GDestroyNotify) g_uri_unref);
  if (url[strlen (url) - 1] == '/')
    url[strlen (url) - 1] = '\0';
  g_setenv ("NAVI_SERVER", url, TRUE);
  if (g_strcmp0 (navi_server_url (), url)) {
    g_test_skip ("the server's address was read before this test");
    return;
  }
  rs.loop = g_main_loop_new (NULL, FALSE);
  navi_route_request_async (&req, NULL, routes_got, &rs);
  g_main_loop_run (rs.loop);
  g_main_loop_unref (rs.loop);
  g_assert_nonnull (rs.routes);
  g_assert_cmpuint (rs.routes->len, >, 0);
  g_autoptr (GArray) at = body_locations (rs.body);
  g_assert_cmpuint (at->len, ==, 4);
  g_assert_cmpfloat (fabs (g_array_index (at, double, 0) - 52.5070), <, 1e-6);
  g_assert_cmpfloat (fabs (g_array_index (at, double, 1) - 13.3320), <, 1e-6);
  g_assert_cmpfloat (fabs (g_array_index (at, double, 2) - 52.5298), <, 1e-6);
  g_assert_cmpfloat (fabs (g_array_index (at, double, 3) - 13.4105), <, 1e-6);
  g_ptr_array_unref (rs.routes);
  g_free (rs.body);
}

/* Home and Work: set (from a card, or from the car's own place), used (Navigate home), changed and removed; navi.ini
 * keeps them as Vibe's "take me home" reads them ([home] and [work]: name, lat, lng) */
static void
test_home_work (void)
{
  g_autofree char *ini = g_build_filename (g_get_user_config_dir (), "vibeos-navi", "navi.ini", NULL);
  NaviSettings *st = navi_settings_load ();
  g_assert_null (st->home);
  g_assert_null (st->work);

  /* Set as Home on the car's own place's card: the address there, at the car's point */
  g_autofree char *where = navi_tap_coordinates (52.5163, 13.3777);
  g_autoptr (NaviPlace) here = navi_place_new (NAVI_PLACE_POINT, where, NULL, 52.5163, 13.3777);
  g_autoptr (NaviPlace) found =
    navi_place_new (NAVI_PLACE_ADDRESS, "Pariser Platz 1", "Mitte, Berlin", 52.5161, 13.379);
  g_autoptr (NaviPlace) named = navi_tap_named (here, found);
  navi_settings_set_home (st, named);
  /* Set as Work on a tapped point of interest's card */
  g_autoptr (NaviPlace) work = navi_place_new (NAVI_PLACE_POI, "Kulturbrauerei", "Prenzlauer Berg", 52.5389, 13.4128);
  work->category = g_strdup ("theatre");
  navi_settings_set_work (st, work);
  g_assert_true (st->home != named && st->work != work); /* copies */
  navi_settings_flush (st);
  g_autoptr (GKeyFile) kf = g_key_file_new ();
  g_assert_true (g_key_file_load_from_file (kf, ini, G_KEY_FILE_NONE, NULL));
  g_autofree char *home_name = g_key_file_get_string (kf, "home", "name", NULL);
  g_assert_cmpstr (home_name, ==, "Pariser Platz 1");
  g_assert_cmpfloat (fabs (g_key_file_get_double (kf, "home", "lat", NULL) - 52.5163), <, 1e-9);
  g_assert_cmpfloat (fabs (g_key_file_get_double (kf, "home", "lng", NULL) - 13.3777), <, 1e-9);
  g_autoptr (NaviPlace) work_read = navi_settings_read_place (kf, "work");
  g_assert_cmpstr (work_read->name, ==, "Kulturbrauerei");
  g_assert_cmpstr (work_read->category, ==, "theatre");

  /* Navigate home: the routes to Home's point */
  NaviRouteRequest req = { 0 };
  navi_tap_route_request (&req, 52.5070, 13.3320, -1, st->home, NULL);
  g_assert_cmpfloat (req.to_lat, ==, 52.5163);
  g_assert_cmpfloat (req.to_lng, ==, 13.3777);

  /* Change: another Home; the same place again is no change */
  g_autoptr (NaviPlace) moved =
    navi_place_new (NAVI_PLACE_ADDRESS, "Rathausstraße 15", "Mitte, Berlin", 52.5186, 13.4083);
  navi_settings_set_home (st, moved);
  navi_settings_set_home (st, st->home);
  g_assert_cmpstr (st->home->name, ==, "Rathausstraße 15");
  /* a nameless place is not one */
  g_autoptr (NaviPlace) nameless = navi_place_new (NAVI_PLACE_POINT, "", NULL, 1, 2);
  navi_settings_set_work (st, nameless);
  g_assert_null (st->work);
  navi_settings_set_work (st, work);

  /* Remove Home: gone from navi.ini, Work kept */
  navi_settings_set_home (st, NULL);
  g_assert_null (st->home);
  navi_settings_flush (st);
  g_autoptr (GKeyFile) after = g_key_file_new ();
  g_assert_true (g_key_file_load_from_file (after, ini, G_KEY_FILE_NONE, NULL));
  g_assert_false (g_key_file_has_group (after, "home"));
  g_assert_null (navi_settings_read_place (after, "home"));
  g_autoptr (NaviPlace) work_after = navi_settings_read_place (after, "work");
  g_assert_cmpstr (work_after->name, ==, "Kulturbrauerei");
  navi_settings_set_work (st, NULL);
  navi_settings_flush (st);
}

int
main (int argc, char **argv)
{
  g_setenv ("LANGUAGE", "en_US", TRUE);
  g_setenv ("LANG", "en_US.UTF-8", TRUE);
  /* English's decimal point (navi_format_distance writes the user's) */
  g_unsetenv ("LC_ALL");
  g_unsetenv ("LC_NUMERIC");
  /* the settings' navi.ini (test_home_work) in a directory of the test's own, and the stand-in routing server on
   * 127.0.0.1 asked straight, through no proxy the machine has (test_tap_navigate) */
  g_autofree char *config = g_dir_make_tmp ("navi-test-XXXXXX", NULL);
  g_setenv ("XDG_CONFIG_HOME", config, TRUE);
  g_setenv ("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/navi/geo", test_geo);
  g_test_add_func ("/navi/compass", test_compass);
  g_test_add_func ("/navi/route/parse", test_route_parse);
  g_test_add_func ("/navi/route/errors", test_route_errors);
  g_test_add_func ("/navi/route/lanes-and-side", test_lanes_and_side);
  g_test_add_func ("/navi/guidance/drive", test_guidance);
  g_test_add_func ("/navi/guidance/upcoming", test_upcoming);
  g_test_add_func ("/navi/guidance/off-route", test_off_route);
  g_test_add_func ("/navi/guidance/alert-text", test_alert_text);
  g_test_add_func ("/navi/guidance/spoken-language", test_spoken_language);
  g_test_add_func ("/navi/mvt", test_mvt);
  g_test_add_func ("/navi/search/fold", test_fold);
  g_test_add_func ("/navi/search/photon", test_photon);
  g_test_add_func ("/navi/search/poi-groups", test_poi_groups);
  g_test_add_func ("/navi/sun", test_sun);
  g_test_add_func ("/navi/compass/late-sensor", test_compass_late_sensor);
  g_test_add_func ("/navi/back", test_back);
  g_test_add_func ("/navi/near", test_near);
  g_test_add_func ("/navi/motion", test_motion);
  g_test_add_func ("/navi/compass/wanted", test_compass_wanted);
  g_test_add_func ("/navi/night-pick", test_night_pick);
  g_test_add_func ("/navi/tap/poi", test_tap_poi);
  g_test_add_func ("/navi/tap/empty", test_tap_empty);
  g_test_add_func ("/navi/tap/long-press", test_tap_long_press);
  g_test_add_func ("/navi/tap/navigate", test_tap_navigate);
  g_test_add_func ("/navi/settings/home-work", test_home_work);
  int status = g_test_run ();
  g_autofree char *ini_dir = g_build_filename (config, "vibeos-navi", NULL);
  g_autofree char *ini = g_build_filename (ini_dir, "navi.ini", NULL);
  g_remove (ini);
  g_rmdir (ini_dir);
  g_rmdir (config);
  return status;
}
