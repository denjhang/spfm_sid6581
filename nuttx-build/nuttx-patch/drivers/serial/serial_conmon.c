/****************************************************************************
 * drivers/serial/serial_conmon.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* Console output mirror.
 *
 * Every byte that the serial layer pushes toward the console -- prompts,
 * command output, and the echo of what the user typed -- is copied into a
 * plain byte stream that any task can read from /dev/conmon.
 *
 * The point is deliberately narrow: the kernel learns nothing about screens,
 * fonts or terminals.  It only says "here is the console's byte stream".
 * Whatever reads /dev/conmon decides what to do with it: an OLED terminal,
 * a scrolling ring, a logger, a network forwarder.
 *
 * Direction is TX only.  A terminal shows exactly what came back from the
 * console, and in a cooked tty that already includes the typed characters
 * because the line discipline echoes them.  Mirroring RX as well would
 * duplicate every keystroke.
 *
 * The tap is callable from any context, including interrupt handlers, so it
 * uses a critical section rather than a mutex and posts a semaphore to wake
 * readers.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/types.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <nuttx/debug.h>

#include <nuttx/irq.h>
#include <nuttx/fs/fs.h>
#include <nuttx/semaphore.h>
#include <nuttx/serial/serial.h>

#ifdef CONFIG_SERIAL_CONMON

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifndef CONFIG_SERIAL_CONMON_BUFSIZE
#  define CONFIG_SERIAL_CONMON_BUFSIZE 4096
#endif

#ifndef CONFIG_SERIAL_CONMON_PATH
#  define CONFIG_SERIAL_CONMON_PATH "/dev/conmon"
#endif

#ifndef CONFIG_SERIAL_NPOLLWAITERS
#  define CONFIG_SERIAL_NPOLLWAITERS 2
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct conmon_dev_s
{
  uint8_t  buf[CONFIG_SERIAL_CONMON_BUFSIZE];
  size_t   head;                 /* Next byte to read */
  size_t   used;                 /* Bytes currently buffered */
  sem_t    waitsem;              /* Readers wait here for new bytes */
  FAR struct pollfd_s *fds[CONFIG_SERIAL_NPOLLWAITERS];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct conmon_dev_s g_conmon;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void conmon_pollnotify(FAR struct conmon_dev_s *priv)
{
  int i;

  for (i = 0; i < CONFIG_SERIAL_NPOLLWAITERS; i++)
    {
      FAR struct pollfd_s *fds = priv->fds[i];

      if (fds != NULL)
        {
          poll_notify(&priv->fds[i], 1, POLLIN);
        }
    }
}

/****************************************************************************
 * Name: conmon_open / close
 ****************************************************************************/

static int conmon_open(FAR struct file *filep)
{
  return OK;
}

static int conmon_close(FAR struct file *filep)
{
  return OK;
}

/****************************************************************************
 * Name: conmon_read
 *
 * Description:
 *   Return whatever is buffered.  Blocking reads wait for at least one byte;
 *   O_NONBLOCK returns -EAGAIN instead of waiting.
 *
 ****************************************************************************/

static ssize_t conmon_read(FAR struct file *filep, FAR char *buffer,
                           size_t buflen)
{
  FAR struct conmon_dev_s *priv = filep->f_inode->i_private;
  irqstate_t flags;
  size_t nread = 0;

  if (buflen == 0)
    {
      return 0;
    }

  for (; ; )
    {
      flags = enter_critical_section();

      while (nread < buflen && priv->used > 0)
        {
          buffer[nread++] = priv->buf[priv->head];
          priv->head = (priv->head + 1) % sizeof(priv->buf);
          priv->used--;
        }

      if (nread > 0)
        {
          /* Re-arming is unnecessary: the semaphore count only wakes a
           * waiter, and a leftover count would turn the next read into a
           * spurious wakeup, which the loop below handles anyway.
           */

          leave_critical_section(flags);
          return nread;
        }

      leave_critical_section(flags);

      if ((filep->f_oflags & O_NONBLOCK) != 0)
        {
          return -EAGAIN;
        }

      /* Wait for the tap to post.  Interruptible: a task that is being
       * killed must not sit here forever.
       */

      if (nxsem_wait(&priv->waitsem) < 0)
        {
          return nread > 0 ? nread : -EINTR;
        }
    }
}

/****************************************************************************
 * Name: conmon_poll
 ****************************************************************************/

static int conmon_poll(FAR struct file *filep, FAR struct pollfd_s *fds,
                       bool setup)
{
  FAR struct conmon_dev_s *priv = filep->f_inode->i_private;
  irqstate_t flags;
  int ret = OK;
  int i;

  flags = enter_critical_section();

  if (setup)
    {
      for (i = 0; i < CONFIG_SERIAL_NPOLLWAITERS; i++)
        {
          if (priv->fds[i] == NULL)
            {
              priv->fds[i] = fds;
              fds->priv    = &priv->fds[i];
              break;
            }
        }

      if (i >= CONFIG_SERIAL_NPOLLWAITERS)
        {
          ret = -EBUSY;
        }
    }
  else
    {
      for (i = 0; i < CONFIG_SERIAL_NPOLLWAITERS; i++)
        {
          if (priv->fds[i] == fds)
            {
              priv->fds[i] = NULL;
              fds->priv    = NULL;
              break;
            }
        }
    }

  if (ret == OK && priv->used > 0)
    {
      poll_notify(&fds, 1, POLLIN);
    }

  leave_critical_section(flags);
  return ret;
}

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct file_operations g_conmon_fops =
{
  conmon_open,    /* open */
  conmon_close,   /* close */
  conmon_read,    /* read */
  NULL,           /* write */
  NULL,           /* seek */
  NULL,           /* ioctl */
  NULL,           /* mmap */
  NULL,           /* truncate */
  conmon_poll,    /* poll */
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: uart_conmon_tap
 *
 * Description:
 *   Called by the serial layer for every block of bytes destined for the
 *   console.  Safe from interrupt context.
 *
 ****************************************************************************/

void uart_conmon_tap(FAR const char *buf, size_t len)
{
  FAR struct conmon_dev_s *priv = &g_conmon;
  irqstate_t flags;
  size_t i;
  bool woke = false;

  if (len == 0)
    {
      return;
    }

  flags = enter_critical_section();

  for (i = 0; i < len; i++)
    {
      if (priv->used >= sizeof(priv->buf))
        {
          /* Full: drop the oldest byte rather than the newest.  A terminal
           * cares about what just happened, not about the head of the log.
           */

          priv->head = (priv->head + 1) % sizeof(priv->buf);
          priv->used--;
        }

      priv->buf[(priv->head + priv->used) % sizeof(priv->buf)] = buf[i];
      priv->used++;
      woke = true;
    }

  leave_critical_section(flags);

  if (woke)
    {
      nxsem_post(&priv->waitsem);
      conmon_pollnotify(priv);
    }
}

/****************************************************************************
 * Name: uart_conmon_register
 *
 * Description:
 *   Create /dev/conmon.  Called once from board bring-up.
 *
 ****************************************************************************/

int uart_conmon_register(void)
{
  nxsem_init(&g_conmon.waitsem, 0, 0);
  nxsem_set_protocol(&g_conmon.waitsem, SEM_PRIO_NONE);

  return register_driver(CONFIG_SERIAL_CONMON_PATH, &g_conmon_fops, 0666,
                         &g_conmon);
}

#endif /* CONFIG_SERIAL_CONMON */
