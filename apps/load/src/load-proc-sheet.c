/* A process's details (load-proc-sheet.h). The confirmations' words are GNOME System Monitor's (procdialogs.cpp),
 * so are the properties' names (procproperties.cpp).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-proc-sheet.h"
#include "load-act.h"
#include "load-format.h"
#include "load-icons.h"

#include <glib/gi18n.h>
#include <signal.h>
#include <spongy-gtk.h>
#include <vibeos.h>

typedef enum {
  V_STATUS,
  V_CPU,
  V_MEMORY,
  V_CPU_TIME,
  V_STARTED,
  V_PRIORITY,
  V_THREADS,
  V_USER,
  V_PARENT,
  V_VIRTUAL,
  V_RESIDENT,
  V_SHARED,
  V_COMMAND,
  V_PROGRAM,
  V_CGROUP,
  V_WCHAN,
  N_VALUES
} Value;

typedef struct {
  GtkWidget        *sheet, *icon, *name, *sub, *gone;
  GtkWidget        *end, *kill, *pause, *pause_label, *pause_icon, *renice;
  GtkWidget        *rows[N_VALUES];
  LoadProcs        *procs;
  LoadProcSheetHost host;
  int               pid;
  guint64           start_ticks;
  char             *name_text;
  gboolean          ended, stopped, in_dialog;
} Sheet;

static Sheet *
sheet_of (GtkWidget *widget)
{
  return g_object_get_data (G_OBJECT (widget), "load-sheet");
}

/* ---- the values ----------------------------------------------------------------------------------------------- */

/* the long ones (a command line, a path) under their names, the others at the row's end */
static gboolean
long_value (Value v)
{
  return v == V_COMMAND || v == V_PROGRAM || v == V_CGROUP || v == V_WCHAN;
}

static void
set_value (Sheet *s, Value v, const char *text)
{
  const char *shown = text && *text ? text : "–";

  if (g_strcmp0 (gtk_label_get_text (GTK_LABEL (s->rows[v])), shown))
    gtk_label_set_text (GTK_LABEL (s->rows[v]), shown);
}

static void
set_size (Sheet *s, Value v, guint64 bytes)
{
  g_autofree char *text = load_format_size (bytes);

  set_value (s, v, text);
}

static void
fill (Sheet *s, const LoadProc *proc)
{
  LoadProcDetails details = { NULL };
  LoadProc *parent = load_procs_get (s->procs, proc->ppid);
  g_autofree char *cpu = load_format_percent (proc->cpu);
  g_autofree char *time = load_format_duration (proc->cpu_ticks, load_procs_ticks (s->procs));
  g_autoptr(GDateTime) started = g_date_time_new_from_unix_local (load_proc_start_time (s->procs, proc));
  g_autofree char *date = started ? vibeos_format_date (started, "yMMMdjmm") : NULL;
  /* TRANSLATORS: a process's priority and its nice value, "Normal (0)" */
  g_autofree char *priority = g_strdup_printf (_("%s (%d)"), load_priority_name (proc->nice), proc->nice);
  g_autofree char *threads = g_strdup_printf ("%d", proc->threads);
  g_autofree char *parent_text = NULL, *sub = NULL;

  if (parent)
    /* TRANSLATORS: the parent process: its name and PID, "systemd (1)" */
    parent_text = g_strdup_printf (_("%s (%d)"), parent->name, parent->pid);
  else if (proc->ppid > 0)
    parent_text = g_strdup_printf ("%d", proc->ppid);
  load_proc_read_details (proc->pid, &details);
  set_value (s, V_STATUS, load_status_name (proc->state));
  set_value (s, V_CPU, cpu);
  set_size (s, V_MEMORY, proc->memory);
  set_value (s, V_CPU_TIME, time);
  set_value (s, V_STARTED, date);
  set_value (s, V_PRIORITY, priority);
  set_value (s, V_THREADS, threads);
  set_value (s, V_USER, proc->user);
  set_value (s, V_PARENT, parent_text);
  set_size (s, V_VIRTUAL, proc->vsize);
  set_size (s, V_RESIDENT, proc->resident);
  set_size (s, V_SHARED, proc->shared);
  set_value (s, V_COMMAND, proc->cmdline);
  set_value (s, V_PROGRAM, details.exe);
  set_value (s, V_CGROUP, details.cgroup);
  set_value (s, V_WCHAN, details.wchan);
  load_proc_details_clear (&details);
  /* TRANSLATORS: under the process's name in its details: its PID and its user, "PID 1234 · pulp" */
  sub = g_strdup_printf (_("PID %d · %s"), proc->pid, proc->user);
  gtk_label_set_text (GTK_LABEL (s->sub), sub);
  gtk_label_set_text (GTK_LABEL (s->name), proc->name);
  g_free (s->name_text);
  s->name_text = g_strdup (proc->name);
  s->stopped = proc->state == 'T' || proc->state == 't';
  gtk_label_set_text (GTK_LABEL (s->pause_label), s->stopped ? _("Resume") : _("Pause"));
  gtk_image_set_from_icon_name (GTK_IMAGE (s->pause_icon), s->stopped ? "load-play-symbolic" : "load-pause-symbolic");
}

static void
set_ended (Sheet *s)
{
  GtkWidget *buttons[] = { s->end, s->kill, s->pause, s->renice };

  if (s->ended)
    return;
  s->ended = TRUE;
  gtk_widget_set_visible (s->gone, TRUE);
  for (guint i = 0; i < G_N_ELEMENTS (buttons); i++)
    gtk_widget_set_sensitive (buttons[i], FALSE);
  set_value (s, V_STATUS, _("Ended"));
  set_value (s, V_CPU, NULL);
}

void
load_proc_sheet_update (GtkWidget *widget)
{
  Sheet *s = sheet_of (widget);
  LoadProc *proc = load_procs_get (s->procs, s->pid);

  if (!proc || proc->start_ticks != s->start_ticks)
    set_ended (s);
  else if (!s->ended)
    fill (s, proc);
}

int
load_proc_sheet_pid (GtkWidget *widget)
{
  return sheet_of (widget)->pid;
}

/* ---- the actions ---------------------------------------------------------------------------------------------- */

typedef struct {
  Sheet *s;
  int    signal;
  int    nice;
} Pending;

static void
on_done (LoadActResult result, const char *message, gpointer data)
{
  Pending *p = data;
  Sheet *s = p->s;

  if (result == LOAD_ACT_DONE && s->host.acted)
    s->host.acted (s->host.data);
  else if (result == LOAD_ACT_FAILED && s->host.message)
    {
      g_autofree char *text = NULL;

      if (p->signal)
        /* TRANSLATORS: an action on a process failed: its name and the reason */
        text = g_strdup_printf (_("Could not signal %s: %s"), s->name_text, message);
      else
        text = g_strdup_printf (_("Could not change the priority of %s: %s"), s->name_text, message);
      s->host.message (text, s->host.data);
    }
  g_object_unref (s->sheet);
  g_free (p);
}

static void
send_signal (Sheet *s, int signal)
{
  Pending *p = g_new0 (Pending, 1);

  p->s = s;
  p->signal = signal;
  /* (the sheet stays alive until the helper is done) */
  g_object_ref (s->sheet);
  load_act_signal (s->pid, signal, on_done, p);
}

static void
on_confirmed (VibeosDialog *dialog, int response, Sheet *s)
{
  int signal = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (dialog), "load-signal"));

  s->in_dialog = FALSE;
  if (response == VIBEOS_RESPONSE_OK && !s->ended)
    send_signal (s, signal);
  g_object_unref (s->sheet);
}

/* GNOME's confirmation: its title, its text, the button */
static void
confirm (Sheet *s, int signal, GtkWidget *anchor)
{
  g_autofree char *title = NULL;
  const char *text, *button;
  VibeosDialog *dialog;

  if (s->in_dialog)
    return;
  switch (signal)
    {
    case SIGKILL:
      /* TRANSLATORS: %s is a process's name */
      title = g_strdup_printf (_("Force stop %s?"), s->name_text);
      text = _("Force stopping processes can result in data loss, crashes, and system failures");
      button = _("Force stop");
      break;
    case SIGSTOP:
      title = g_strdup_printf (_("Temporarily stop %s?"), s->name_text);
      text = _("Stopping (pausing) processes can result in data loss, crashes, and system failures");
      button = _("Pause");
      break;
    default:
      title = g_strdup_printf (_("End %s?"), s->name_text);
      text = _("Ending processes can result in data loss, crashes, and system failures");
      button = _("End");
      break;
    }
  dialog = vibeos_dialog_new (title);
  vibeos_dialog_set_message (dialog, text);
  vibeos_dialog_add_button (dialog, _("Cancel"), VIBEOS_RESPONSE_CANCEL);
  vibeos_dialog_add_button (dialog, button, VIBEOS_RESPONSE_OK);
  g_object_set_data (G_OBJECT (dialog), "load-signal", GINT_TO_POINTER (signal));
  g_object_ref (s->sheet);
  s->in_dialog = TRUE;
  g_signal_connect (dialog, "response", G_CALLBACK (on_confirmed), s);
  vibeos_dialog_present (dialog, anchor);
}

static void
on_end (GtkWidget *button, Sheet *s)
{
  confirm (s, SIGTERM, button);
}

static void
on_kill (GtkWidget *button, Sheet *s)
{
  confirm (s, SIGKILL, button);
}

static void
on_pause (GtkWidget *button, Sheet *s)
{
  if (s->stopped)
    send_signal (s, SIGCONT);
  else
    confirm (s, SIGSTOP, button);
}

static void
on_priority_row (GtkWidget *row, Sheet *s)
{
  int index = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (row), "load-index"));
  Pending *p;

  vibeos_settings_mark_only (row);
  if (s->ended)
    return;
  p = g_new0 (Pending, 1);
  p->s = s;
  p->nice = load_priority_nice (index);
  g_object_ref (s->sheet);
  load_act_renice (s->pid, p->nice, on_done, p);
  vibeos_sheet_back (VIBEOS_SHEET (s->sheet));
}

/* GNOME's five priorities, the nice value each sets, the mark on the one the process has */
static void
on_renice (GtkWidget *button, Sheet *s)
{
  LoadProc *proc = load_procs_get (s->procs, s->pid);
  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *list = vibeos_card_list_new (), *note;

  for (int i = 0; i < LOAD_N_PRIORITIES; i++)
    {
      /* TRANSLATORS: a priority in the picker, with the nice value it sets: "High (-5)" */
      g_autofree char *name = g_strdup_printf (_("%s (%d)"), load_priority_label (i), load_priority_nice (i));
      GtkWidget *row = vibeos_list_row_new (name, NULL);

      vibeos_settings_row_set_mark (row, vibeos_settings_mark_new (proc && proc->nice == load_priority_nice (i)));
      vibeos_list_row_set_activatable (VIBEOS_LIST_ROW (row), TRUE);
      g_object_set_data (G_OBJECT (row), "load-index", GINT_TO_POINTER (i));
      g_signal_connect (row, "clicked", G_CALLBACK (on_priority_row), s);
      vibeos_card_list_append (VIBEOS_CARD_LIST (list), row);
    }
  vibeos_card_list_set_margins (VIBEOS_CARD_LIST (list), 8, 0);
  gtk_box_append (GTK_BOX (content), list);
  note = gtk_label_new (_("A higher priority gets the processor sooner. Raising a priority, or changing another "
                          "user's process, asks for your PIN or pattern."));
  gtk_label_set_wrap (GTK_LABEL (note), TRUE);
  gtk_label_set_xalign (GTK_LABEL (note), 0);
  gtk_widget_add_css_class (note, "load-note");
  gtk_box_append (GTK_BOX (content), note);
  vibeos_sheet_push (VIBEOS_SHEET (s->sheet), _("Change priority"), content);
}

/* ---- the sheet ------------------------------------------------------------------------------------------------ */

static GtkWidget *
action_button (const char *icon, const char *text, const char *style, GtkWidget **label_out, GtkWidget **icon_out)
{
  GtkWidget *button = gtk_button_new (), *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *image = gtk_image_new_from_icon_name (icon), *label = gtk_label_new (text);

  gtk_image_set_pixel_size (GTK_IMAGE (image), 16);
  /* a long word ("Anhalten erzwingen") on two lines rather than cut */
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (label), PANGO_WRAP_WORD);
  /* (its width the line's, unwrapped, when that fits) */
  gtk_label_set_natural_wrap_mode (GTK_LABEL (label), GTK_NATURAL_WRAP_NONE);
  gtk_label_set_justify (GTK_LABEL (label), GTK_JUSTIFY_CENTER);
  gtk_box_append (GTK_BOX (box), image);
  gtk_box_append (GTK_BOX (box), label);
  gtk_widget_set_halign (box, GTK_ALIGN_CENTER);
  gtk_button_set_child (GTK_BUTTON (button), box);
  gtk_widget_add_css_class (button, style);
  gtk_widget_add_css_class (button, "load-action");
  gtk_widget_set_hexpand (button, TRUE);
  if (label_out)
    *label_out = label;
  if (icon_out)
    *icon_out = image;
  return button;
}

/* a card of the properties under a header, as GNOME's Properties dialog lists them: each a name and its value */
static GtkWidget *
group (GtkWidget *content, const char *title)
{
  GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

  if (title)
    {
      GtkWidget *header = gtk_label_new (title);

      gtk_label_set_xalign (GTK_LABEL (header), 0);
      gtk_widget_add_css_class (header, "vibeos-card-list-header");
      gtk_widget_add_css_class (header, "load-props-header");
      gtk_box_append (GTK_BOX (content), header);
    }
  gtk_widget_add_css_class (card, "vibeos-card");
  gtk_widget_add_css_class (card, "load-props");
  gtk_box_append (GTK_BOX (content), card);
  return card;
}

static void
value_row (Sheet *s, GtkWidget *card, Value v, const char *title)
{
  gboolean wide = long_value (v);
  GtkWidget *row = gtk_box_new (wide ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, wide ? 2 : 16);
  GtkWidget *name = gtk_label_new (title), *value = gtk_label_new ("–");

  gtk_label_set_xalign (GTK_LABEL (name), 0);
  gtk_label_set_wrap (GTK_LABEL (name), TRUE);
  gtk_widget_add_css_class (name, "load-prop-name");
  gtk_label_set_xalign (GTK_LABEL (value), wide ? 0 : 1);
  /* (a short one whole, its name wrapping beside it if need be) */
  gtk_label_set_wrap (GTK_LABEL (value), wide);
  gtk_label_set_wrap_mode (GTK_LABEL (value), PANGO_WRAP_WORD_CHAR);
  gtk_widget_set_valign (value, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class (value, "load-prop-value");
  gtk_widget_set_hexpand (wide ? value : name, TRUE);
  gtk_box_append (GTK_BOX (row), name);
  gtk_box_append (GTK_BOX (row), value);
  gtk_widget_add_css_class (row, "load-prop");
  if (gtk_widget_get_first_child (card))
    gtk_widget_add_css_class (row, "load-prop-next");
  gtk_accessible_update_relation (GTK_ACCESSIBLE (value), GTK_ACCESSIBLE_RELATION_LABELLED_BY, name, NULL, -1);
  gtk_box_append (GTK_BOX (card), row);
  s->rows[v] = value;
}

static void
on_closed (VibeosSheet *sheet, Sheet *s)
{
  if (s->host.closed)
    s->host.closed (s->host.data);
}

static void
sheet_free (gpointer data)
{
  Sheet *s = data;

  g_free (s->name_text);
  g_free (s);
}

GtkWidget *
load_proc_sheet_open (GtkWidget *parent, LoadProcs *procs, int pid, const LoadProcSheetHost *host)
{
  LoadProc *proc = load_procs_get (procs, pid);
  Sheet *s;
  GtkWidget *content, *head, *names, *grid, *list, *scroll;
  g_autoptr(GIcon) icon = NULL;

  if (!proc)
    return NULL;
  s = g_new0 (Sheet, 1);
  s->procs = procs;
  s->host = *host;
  s->pid = pid;
  s->start_ticks = proc->start_ticks;
  s->sheet = vibeos_sheet_new (NULL);
  g_object_set_data_full (G_OBJECT (s->sheet), "load-sheet", s, sheet_free);
  vibeos_sheet_set_full_height (VIBEOS_SHEET (s->sheet), TRUE);
  content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class (content, "load-sheet");

  /* its icon and name, PID and user */
  head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 16);
  gtk_widget_add_css_class (head, "load-sheet-head");
  icon = load_proc_icon (proc);
  s->icon = gtk_image_new_from_gicon (icon);
  gtk_image_set_pixel_size (GTK_IMAGE (s->icon), 48);
  gtk_widget_add_css_class (s->icon, "load-sheet-icon");
  names = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_valign (names, GTK_ALIGN_CENTER);
  s->name = gtk_label_new (NULL);
  gtk_widget_add_css_class (s->name, "load-sheet-name");
  gtk_label_set_wrap (GTK_LABEL (s->name), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (s->name), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (GTK_LABEL (s->name), 0);
  gtk_accessible_update_property (GTK_ACCESSIBLE (s->name), GTK_ACCESSIBLE_PROPERTY_LEVEL, 1, -1);
  s->sub = gtk_label_new (NULL);
  gtk_widget_add_css_class (s->sub, "load-sheet-sub");
  gtk_label_set_xalign (GTK_LABEL (s->sub), 0);
  gtk_label_set_ellipsize (GTK_LABEL (s->sub), PANGO_ELLIPSIZE_END);
  s->gone = gtk_label_new (_("This process has ended"));
  gtk_widget_add_css_class (s->gone, "load-sheet-gone");
  gtk_label_set_xalign (GTK_LABEL (s->gone), 0);
  gtk_widget_set_visible (s->gone, FALSE);
  gtk_box_append (GTK_BOX (names), s->name);
  gtk_box_append (GTK_BOX (names), s->sub);
  gtk_box_append (GTK_BOX (names), s->gone);
  gtk_box_append (GTK_BOX (head), s->icon);
  gtk_box_append (GTK_BOX (head), names);
  gtk_box_append (GTK_BOX (content), head);

  /* the actions, two by two */
  grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (grid), TRUE);
  gtk_grid_set_column_spacing (GTK_GRID (grid), 8);
  gtk_grid_set_row_spacing (GTK_GRID (grid), 8);
  gtk_widget_add_css_class (grid, "load-actions");
  s->end = action_button ("load-xmark-symbolic", _("End"), "vibeos-filled-button", NULL, NULL);
  s->kill = action_button ("load-ban-symbolic", _("Force stop"), "vibeos-outlined-button", NULL, NULL);
  s->pause = action_button ("load-pause-symbolic", _("Pause"), "vibeos-tonal-button", &s->pause_label,
                            &s->pause_icon);
  /* (the page it opens is "Change priority") */
  s->renice = action_button ("load-sliders-symbolic", _("Priority"), "vibeos-tonal-button", NULL, NULL);
  gtk_widget_add_css_class (s->kill, "load-danger");
  g_signal_connect (s->end, "clicked", G_CALLBACK (on_end), s);
  g_signal_connect (s->kill, "clicked", G_CALLBACK (on_kill), s);
  g_signal_connect (s->pause, "clicked", G_CALLBACK (on_pause), s);
  g_signal_connect (s->renice, "clicked", G_CALLBACK (on_renice), s);
  gtk_grid_attach (GTK_GRID (grid), s->end, 0, 0, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), s->kill, 1, 0, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), s->pause, 0, 1, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), s->renice, 1, 1, 1, 1);
  gtk_box_append (GTK_BOX (content), grid);

  /* the properties, as GNOME's Properties dialog has them */
  list = group (content, NULL);
  value_row (s, list, V_STATUS, _("Status"));
  value_row (s, list, V_CPU, _("CPU"));
  value_row (s, list, V_MEMORY, _("Memory"));
  value_row (s, list, V_CPU_TIME, _("CPU Time"));
  value_row (s, list, V_STARTED, _("Started"));
  value_row (s, list, V_PRIORITY, _("Priority"));
  value_row (s, list, V_THREADS, _("Threads"));
  value_row (s, list, V_USER, _("User"));
  value_row (s, list, V_PARENT, _("Parent process"));
  list = group (content, _("Memory"));
  value_row (s, list, V_VIRTUAL, _("Virtual Memory"));
  value_row (s, list, V_RESIDENT, _("Resident Memory"));
  value_row (s, list, V_SHARED, _("Shared Memory"));
  list = group (content, _("Program"));
  value_row (s, list, V_COMMAND, _("Command Line"));
  value_row (s, list, V_PROGRAM, _("Program"));
  value_row (s, list, V_CGROUP, _("Control Group"));
  value_row (s, list, V_WCHAN, _("Waiting Channel"));

  scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), content);
  gtk_widget_set_vexpand (scroll, TRUE);
  vibeos_sheet_set_content (VIBEOS_SHEET (s->sheet), scroll);
  g_signal_connect (s->sheet, "closed", G_CALLBACK (on_closed), s);
  fill (s, proc);
  vibeos_sheet_present (VIBEOS_SHEET (s->sheet), parent);
  return s->sheet;
}
