/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c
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

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/irq.h>
#include <nuttx/ioexpander/gpio.h>

#include <arch/board/board.h>

#include "rp23xx_gpio.h"

#ifdef CONFIG_DEV_GPIO

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Every GPIO line is exposed, minus the ones the board hands to something
 * else at power-on.  Registering a line is free of side effects (see below),
 * so covering the whole port costs nothing and means a pin added later does
 * not need another firmware change.
 *
 * Skipped here, with the reason they must not be driven as generic GPIO:
 *
 *   23  PICO_SMPS_MODE_PIN  - sampled at reset to pick the regulator mode
 *   24  PICO_VBUS_PIN       - VBUS presence sense
 *   29  PICO_VSYS_PIN       - VSYS divider, also ADC3
 */

#define GPIO_DEV_NPINS  RP23XX_GPIO_NUM

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct rp23xx_gpio_dev_s
{
  struct gpio_dev_s gpio;  /* Must come first: the upper half casts to this */
  uint8_t           pin;   /* GPIO number                                 */
  pin_interrupt_t   callback;
  uint32_t          intrmode;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int  rp23xx_gpio_dev_read(FAR struct gpio_dev_s *dev,
                                 FAR bool *value);
static int  rp23xx_gpio_dev_write(FAR struct gpio_dev_s *dev, bool value);
static int  rp23xx_gpio_dev_attach(FAR struct gpio_dev_s *dev,
                                   pin_interrupt_t callback);
static int  rp23xx_gpio_dev_enable(FAR struct gpio_dev_s *dev, bool enable);
static int  rp23xx_gpio_dev_setpintype(FAR struct gpio_dev_s *dev,
                                       enum gpio_pintype_e pintype);
static int  rp23xx_gpio_dev_setdebounce(FAR struct gpio_dev_s *dev,
                                        unsigned long duration);
static int  rp23xx_gpio_dev_setmask(FAR struct gpio_dev_s *dev, bool mask);
static int  rp23xx_gpio_dev_toggle(FAR struct gpio_dev_s *dev,
                                   FAR bool *value);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct gpio_operations_s g_rp23xx_gpio_ops =
{
  rp23xx_gpio_dev_read,
  rp23xx_gpio_dev_write,
  rp23xx_gpio_dev_attach,
  rp23xx_gpio_dev_enable,
  rp23xx_gpio_dev_setpintype,
  rp23xx_gpio_dev_setdebounce,
  rp23xx_gpio_dev_setmask,
  rp23xx_gpio_dev_toggle,
};

static struct rp23xx_gpio_dev_s g_rp23xx_gpio[GPIO_DEV_NPINS];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_gpio_dev_apply
 *
 * Description:
 *   Make the pin's hardware match its pintype.  Called from setpintype and
 *   lazily from write, never at registration -- see the note on
 *   rp23xx_gpio_dev_initialize.
 *
 ****************************************************************************/

static int rp23xx_gpio_dev_apply(FAR struct rp23xx_gpio_dev_s *priv,
                                 enum gpio_pintype_e pintype)
{
  switch (pintype)
    {
      case GPIO_INPUT_PIN:
        rp23xx_gpio_set_pulls(priv->pin, 0, 0);
        rp23xx_gpio_setdir(priv->pin, false);
        break;

      case GPIO_INPUT_PIN_PULLUP:
        rp23xx_gpio_set_pulls(priv->pin, 1, 0);
        rp23xx_gpio_setdir(priv->pin, false);
        break;

      case GPIO_INPUT_PIN_PULLDOWN:
        rp23xx_gpio_set_pulls(priv->pin, 0, 1);
        rp23xx_gpio_setdir(priv->pin, false);
        break;

      case GPIO_OUTPUT_PIN:
      case GPIO_OUTPUT_PIN_OPENDRAIN:
        rp23xx_gpio_setdir(priv->pin, true);
        break;

      default:
        /* Interrupt types are inputs with a trigger; the trigger itself is
         * programmed in enable, where the callback is also known.
         */

        if (pintype >= GPIO_INTERRUPT_PIN)
          {
            rp23xx_gpio_setdir(priv->pin, false);
            break;
          }

        return -EINVAL;
    }

  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_read
 ****************************************************************************/

static int rp23xx_gpio_dev_read(FAR struct gpio_dev_s *dev, FAR bool *value)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;

  DEBUGASSERT(priv != NULL && value != NULL);

  *value = rp23xx_gpio_get(priv->pin);
  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_write
 *
 * Description:
 *   Drive the pin.  The first write also switches the pad to SIO output, so
 *   a line nobody has touched yet starts out untouched rather than being
 *   claimed at boot.
 *
 ****************************************************************************/

static int rp23xx_gpio_dev_write(FAR struct gpio_dev_s *dev, bool value)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;

  DEBUGASSERT(priv != NULL);

  if (priv->gpio.gp_pintype != GPIO_OUTPUT_PIN &&
      priv->gpio.gp_pintype != GPIO_OUTPUT_PIN_OPENDRAIN)
    {
      return -EACCES;
    }

  rp23xx_gpio_init(priv->pin);
  rp23xx_gpio_setdir(priv->pin, true);
  rp23xx_gpio_put(priv->pin, value);
  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_toggle
 ****************************************************************************/

static int rp23xx_gpio_dev_toggle(FAR struct gpio_dev_s *dev, FAR bool *value)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;
  bool next;

  DEBUGASSERT(priv != NULL);

  next = !rp23xx_gpio_get(priv->pin);
  rp23xx_gpio_init(priv->pin);
  rp23xx_gpio_setdir(priv->pin, true);
  rp23xx_gpio_put(priv->pin, next);

  if (value != NULL)
    {
      *value = next;
    }

  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_isr
 ****************************************************************************/

static int rp23xx_gpio_dev_isr(int irq, FAR void *context, FAR void *arg)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)arg;

  DEBUGASSERT(priv != NULL);

  rp23xx_gpio_clear_interrupt(priv->pin, true, true);

  if (priv->callback != NULL)
    {
      return priv->callback(&priv->gpio, priv->pin);
    }

  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_attach
 ****************************************************************************/

static int rp23xx_gpio_dev_attach(FAR struct gpio_dev_s *dev,
                                  pin_interrupt_t callback)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;

  DEBUGASSERT(priv != NULL);

  priv->callback = callback;
  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_enable
 ****************************************************************************/

static int rp23xx_gpio_dev_enable(FAR struct gpio_dev_s *dev, bool enable)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;

  DEBUGASSERT(priv != NULL);

  if (priv->gpio.gp_pintype < GPIO_INTERRUPT_PIN)
    {
      return -EINVAL;
    }

  if (enable)
    {
      if (priv->callback == NULL)
        {
          return -EINVAL;
        }

      rp23xx_gpio_init(priv->pin);
      rp23xx_gpio_setdir(priv->pin, false);
      rp23xx_gpio_irq_attach(priv->pin, priv->intrmode,
                             rp23xx_gpio_dev_isr, priv);
      rp23xx_gpio_enable_irq(priv->pin);
    }
  else
    {
      rp23xx_gpio_disable_irq(priv->pin);
    }

  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_setpintype
 ****************************************************************************/

static int rp23xx_gpio_dev_setpintype(FAR struct gpio_dev_s *dev,
                                      enum gpio_pintype_e pintype)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;
  int ret;

  DEBUGASSERT(priv != NULL);

  if (pintype >= GPIO_NPINTYPES)
    {
      return -EINVAL;
    }

  /* Map the upper half's interupt flavour onto the chip's trigger modes */

  switch (pintype)
    {
      case GPIO_INTERRUPT_HIGH_PIN:
      case GPIO_INTERRUPT_HIGH_PIN_WAKEUP:
        priv->intrmode = RP23XX_GPIO_INTR_LEVEL_HIGH;
        break;

      case GPIO_INTERRUPT_LOW_PIN:
      case GPIO_INTERRUPT_LOW_PIN_WAKEUP:
        priv->intrmode = RP23XX_GPIO_INTR_LEVEL_LOW;
        break;

      case GPIO_INTERRUPT_RISING_PIN:
      case GPIO_INTERRUPT_RISING_PIN_WAKEUP:
        priv->intrmode = RP23XX_GPIO_INTR_EDGE_HIGH;
        break;

      case GPIO_INTERRUPT_FALLING_PIN:
      case GPIO_INTERRUPT_FALLING_PIN_WAKEUP:
        priv->intrmode = RP23XX_GPIO_INTR_EDGE_LOW;
        break;

      default:
        /* Plain edge/both: use the rising edge, which is what a button
         * press produces first.
         */

        priv->intrmode = RP23XX_GPIO_INTR_EDGE_HIGH;
        break;
    }

  ret = rp23xx_gpio_dev_apply(priv, pintype);
  if (ret < 0)
    {
      return ret;
    }

  priv->gpio.gp_pintype = pintype;
  return OK;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_setdebounce
 *
 * Description:
 *   Accepted and ignored: the RP23xx pad has no debounce hardware, and the
 *   upper half already rate-limits nothing.  Reporting success would be a
 *   lie, so report ENOSYS instead -- a caller that cares can filter in user
 *   space.
 *
 ****************************************************************************/

static int rp23xx_gpio_dev_setdebounce(FAR struct gpio_dev_s *dev,
                                       unsigned long duration)
{
  (void)dev;
  (void)duration;
  return -ENOSYS;
}

/****************************************************************************
 * Name: rp23xx_gpio_dev_setmask
 ****************************************************************************/

static int rp23xx_gpio_dev_setmask(FAR struct gpio_dev_s *dev, bool mask)
{
  FAR struct rp23xx_gpio_dev_s *priv = (FAR struct rp23xx_gpio_dev_s *)dev;

  DEBUGASSERT(priv != NULL);

  if (priv->gpio.gp_pintype < GPIO_INTERRUPT_PIN)
    {
      return -EINVAL;
    }

  if (mask)
    {
      rp23xx_gpio_disable_irq(priv->pin);
    }
  else
    {
      rp23xx_gpio_enable_irq(priv->pin);
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_gpio_dev_initialize
 *
 * Description:
 *   Register every GPIO line as /dev/gpioN so it can be read and driven from
 *   NSH (`gpio -o 1 /dev/gpio25`) or from a hot-loaded ELF application via
 *   open()/GPIOC_WRITE.
 *
 *   **Registration touches no hardware.**  A pin's pad is configured on the
 *   first write, or when its pintype is changed.  That is deliberate and it
 *   is the reason this can safely cover the whole port: a line that belongs
 *   to I2C, WS2812 or a PIO state machine is only claimed if somebody
 *   actually writes to it.  Anything that configured pads at registration
 *   time would steal those lines at boot.
 *
 ****************************************************************************/

int rp23xx_gpio_dev_initialize(void)
{
  int i;
  int ret;

  for (i = 0; i < GPIO_DEV_NPINS; i++)
    {
      if (i == 23 || i == 24 || i == 29)
        {
          continue;   /* System pins, see the note at the top */
        }

      g_rp23xx_gpio[i].pin           = (uint8_t)i;
      g_rp23xx_gpio[i].gpio.gp_pintype = GPIO_OUTPUT_PIN;
      g_rp23xx_gpio[i].gpio.gp_ops     = &g_rp23xx_gpio_ops;
      g_rp23xx_gpio[i].callback      = NULL;
      g_rp23xx_gpio[i].intrmode      = RP23XX_GPIO_INTR_EDGE_HIGH;

      ret = gpio_pin_register(&g_rp23xx_gpio[i].gpio, i);
      if (ret == -EEXIST)
        {
          /* The board's own src/rp23xx_gpio.c registers a handful of pins
           * (output 25, input 6, interrupt 14 on this board) before we run.
           * Those already answer /dev/gpioN, so the line is covered; carry on
           * rather than abandoning the whole port at the first collision.
           */

          continue;
        }

      if (ret < 0)
        {
          gpioerr("ERROR: failed to register /dev/gpio%d: %d\n", i, ret);
          return ret;
        }
    }

  return OK;
}

#endif /* CONFIG_DEV_GPIO */
