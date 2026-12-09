/* This testcase is part of GDB, the GNU debugger.

   Copyright 2026 Free Software Foundation, Inc.
   Copyright (C) 2026 Intel Corporation.

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see  <http://www.gnu.org/licenses/>.  */

#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#define MAX_THREADS 16

/* Number of threads that raise SIGSEGV besides the main thread.  The test
   reads it to know how many signals to expect.  */
volatile int nr_threads = 5;

/* Set to zero by the test to let the main thread raise the only SIGSEGV.  */
volatile int threads_raise = 1;

/* How many SIGSEGV the program received.  */
volatile int sigsegv_count = 0;

/* How long the junk query sleeps in the inferior, in seconds.  Sleeping is
   the point of it: the other threads raise their own SIGSEGV while the
   inferior call made by the catchpoint is running.  */
volatile int query_seconds = 3;

/* The answer of the junk query: non-zero to let GDB pass the signal to the
   program, zero to make it stop.  */
volatile int query_answer = 1;

/* How many times the junk query ran.  A SIGSEGV that the catchpoint handled
   without asking the program would leave this below SIGSEGV_COUNT.  */
volatile int query_count = 0;

/* Released once every thread is ready, so that the threads raise their
   signals at about the same time.  */
static pthread_barrier_t barrier;

void
sigsegv_handler (int sig)
{
  sigsegv_count++;
}

/* Called by the catchpoint with an inferior call.  */

int
query_junk (void)
{
  query_count++;
  sleep (query_seconds);
  return query_answer;
}

static void *
thread_func (void *arg)
{
  pthread_barrier_wait (&barrier);
  if (threads_raise)
    raise (SIGSEGV);  /* Thread SIGSEGV.  */
  return NULL;
}

void
all_done (void)
{
  /* Break at all_done.  */
}

int
main (int argc, char *argv[])
{
  pthread_t threads[MAX_THREADS];
  int i;

  signal (SIGSEGV, sigsegv_handler);
  pthread_barrier_init (&barrier, NULL, nr_threads + 1);

  for (i = 0; i < nr_threads; i++)
    pthread_create (&threads[i], NULL, thread_func, NULL);

  pthread_barrier_wait (&barrier);  /* All threads are ready.  */
  raise (SIGSEGV);  /* Main SIGSEGV.  */

  for (i = 0; i < nr_threads; i++)
    pthread_join (threads[i], NULL);

  all_done ();
  return 0;
}
