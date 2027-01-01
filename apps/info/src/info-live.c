/* Sensors' numbers without waiting for a sensor (info-live.h) */
#include "info-live.h"
#include "info-sysfs.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <linux/time_types.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define N_SLOTS  256u         /* a power of two; a phone has 30 to 70 sensors */
#define PATH_LEN 96           /* "/sys/class/thermal/thermal_zone30/temp" */
#define READERS  8            /* the most reads the kernel runs at a time for this app */

typedef struct {
  char     path[PATH_LEN];    /* "": free */
  char     text[32];          /* what the kernel reads into */
  gint64   value;
  int      fd;                /* while a read is out */
  gboolean out;               /* a read is out */
  gboolean known;             /* `value` is the sensor's last answer */
  gboolean late;              /* it missed a wait once: not waited for again */
  gboolean silent;            /* it was late and had no answer: not asked again */
} Slot;

static Slot slots[N_SLOTS];
static guint waited;          /* the reads out that info_live_wait waits for */
static guint patience = 20;

static struct {
  int                  fd;    /* 0: not tried yet, -1: no io_uring here */
  guint                queued;
  guint               *sq_tail, *sq_mask, *sq_array, *cq_head, *cq_tail, *cq_mask;
  struct io_uring_sqe *sqes;
  struct io_uring_cqe *cqes;
} ring;

/* ---- the ring ------------------------------------------------------------------------------------------------- */

static void
ring_open (void)
{
  struct io_uring_params p = { 0 };
  guint readers[2] = { READERS, READERS };
  gsize size;
  char *map;
  int fd = syscall (__NR_io_uring_setup, N_SLOTS, &p);

  ring.fd = -1;
  if (fd < 0)
    return;
  /* one mapping for both rings (Linux 5.4), a wait that ends (5.11) */
  if (!(p.features & IORING_FEAT_SINGLE_MMAP) || !(p.features & IORING_FEAT_EXT_ARG))
    {
      close (fd);
      return;
    }
  size = MAX (p.sq_off.array + p.sq_entries * sizeof (guint), p.cq_off.cqes + p.cq_entries * sizeof *ring.cqes);
  map = mmap (NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQ_RING);
  if (map == MAP_FAILED)
    {
      close (fd);
      return;
    }
  ring.sqes = mmap (NULL, p.sq_entries * sizeof *ring.sqes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd,
                    IORING_OFF_SQES);
  if (ring.sqes == MAP_FAILED)
    {
      munmap (map, size);
      close (fd);
      return;
    }
  ring.sq_tail = (guint *) (map + p.sq_off.tail);
  ring.sq_mask = (guint *) (map + p.sq_off.ring_mask);
  ring.sq_array = (guint *) (map + p.sq_off.array);
  ring.cq_head = (guint *) (map + p.cq_off.head);
  ring.cq_tail = (guint *) (map + p.cq_off.tail);
  ring.cq_mask = (guint *) (map + p.cq_off.ring_mask);
  ring.cqes = (struct io_uring_cqe *) (map + p.cq_off.cqes);
  syscall (__NR_io_uring_register, fd, IORING_REGISTER_IOWQ_MAX_WORKERS, readers, 2);
  ring.fd = fd;
}

/* a slot has at most one read out, so the ring, as long as the table, always has room */
static void
ring_queue (guint i)
{
  guint tail = *ring.sq_tail, at = tail & *ring.sq_mask;
  struct io_uring_sqe *sqe = &ring.sqes[at];

  memset (sqe, 0, sizeof *sqe);
  sqe->opcode = IORING_OP_READ;
  /* off this thread from the start: a sysfs file always polls as readable, so the kernel would try the read right in
   * io_uring_enter, and sleep there with the driver */
  sqe->flags = IOSQE_ASYNC;
  sqe->fd = slots[i].fd;
  sqe->addr = (guintptr) slots[i].text;
  sqe->len = sizeof slots[i].text - 1;
  sqe->user_data = i;
  ring.sq_array[at] = at;
  __atomic_store_n (ring.sq_tail, tail + 1, __ATOMIC_RELEASE);
  ring.queued++;
}

/* hand over what is queued, and wait for `want` answers until `until` (g_get_monotonic_time's) */
static void
ring_enter (guint want, gint64 until)
{
  gint64 left = MAX (until - g_get_monotonic_time (), 0);
  struct __kernel_timespec ts = { .tv_sec = left / G_USEC_PER_SEC, .tv_nsec = left % G_USEC_PER_SEC * 1000 };
  struct io_uring_getevents_arg arg = { .ts = (guintptr) &ts };
  int n = syscall (__NR_io_uring_enter, ring.fd, ring.queued, want, IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG,
                   &arg, sizeof arg);

  if (n > 0)
    ring.queued -= MIN ((guint) n, ring.queued);
}

/* ---- the answers ---------------------------------------------------------------------------------------------- */

static void
answered (Slot *s, gssize n)
{
  char *end;

  close (s->fd);
  s->out = FALSE;
  if (!s->late)
    waited--;
  s->known = FALSE;
  if (n > 0)
    {
      s->text[n] = '\0';
      s->value = g_ascii_strtoll (s->text, &end, 0);
      s->known = end != s->text;
    }
  if (s->late && !s->known)
    s->silent = TRUE;
}

static void
ring_take (void)
{
  guint head = *ring.cq_head;

  while (head != __atomic_load_n (ring.cq_tail, __ATOMIC_ACQUIRE))
    {
      const struct io_uring_cqe *cqe = &ring.cqes[head & *ring.cq_mask];

      answered (&slots[cqe->user_data], cqe->res);
      __atomic_store_n (ring.cq_head, ++head, __ATOMIC_RELEASE);
    }
}

/* the path's slot; a new one when there is none and `add`; NULL when there is no room */
static Slot *
slot_for (const char *path, gboolean add)
{
  guint at = g_str_hash (path);

  if (strlen (path) >= PATH_LEN)
    return NULL;
  for (guint n = 0; n < N_SLOTS; n++, at++)
    {
      Slot *s = &slots[at % N_SLOTS];

      if (!strcmp (s->path, path))
        return s;
      if (!*s->path)
        {
          if (add)
            strcpy (s->path, path);
          return add ? s : NULL;
        }
    }
  return NULL;
}

void
info_live_ask (const char *path)
{
  Slot *s = slot_for (path, TRUE);
  g_autofree char *full = NULL;
  gint64 start;

  if (!s || s->out || s->silent)
    return;
  if (!ring.fd)
    ring_open ();
  full = info_path (path);
  s->fd = open (full, O_RDONLY | O_CLOEXEC);
  if (s->fd < 0)
    {
      s->known = FALSE;
      return;
    }
  s->out = TRUE;
  if (!s->late)
    waited++;
  if (ring.fd >= 0)
    {
      ring_queue (s - slots);
      return;
    }
  start = g_get_monotonic_time ();
  answered (s, read (s->fd, s->text, sizeof s->text - 1));
  if (g_get_monotonic_time () - start > MAX (patience, 100) * 1000)
    {
      s->silent = TRUE;
      s->known = FALSE;
    }
}

void
info_live_wait (void)
{
  gint64 until = g_get_monotonic_time () + patience * 1000;

  if (ring.fd <= 0)
    return;
  do
    {
      ring_enter (waited, until);
      ring_take ();
    }
  while ((waited || ring.queued) && g_get_monotonic_time () < until);
  if (!waited)
    return;
  for (guint i = 0; i < N_SLOTS; i++)
    if (slots[i].out && !slots[i].late)
      {
        slots[i].late = TRUE;
        waited--;
      }
}

gboolean
info_live_get (const char *path, gint64 *value)
{
  Slot *s = slot_for (path, FALSE);

  if (!s || !s->known)
    return FALSE;
  *value = s->value;
  return TRUE;
}

void
info_live_set_patience (guint ms)
{
  patience = ms;
}
