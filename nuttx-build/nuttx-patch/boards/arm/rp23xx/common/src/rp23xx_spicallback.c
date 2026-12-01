/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_spicallback.c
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

#include <errno.h>

#include <nuttx/spi/spi.h>

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_spi0register, rp23xx_spi1register
 *
 * Description:
 *   The rp23xx SPI driver points its registercallback op at these names
 *   whenever CONFIG_SPI_CALLBACK is set, which SPI-attached MMC/SD needs
 *   (CONFIG_MMCSD_SPI selects it).  Upstream never supplied them for this
 *   chip, so linking a configuration with both SPI and an SPI SD card fails
 *   on undefined references.
 *
 *   The callback exists so a card-detect line can notify the MMC/SD driver
 *   that the media changed.  This board has no card-detect wired, so the
 *   honest implementation is to accept the registration and never fire.
 *
 *   Returning -ENOSYS would be worse: mmcsd_spi treats a failed registration
 *   as a probe failure and the card never mounts at all.
 *
 ****************************************************************************/

#ifdef CONFIG_SPI_CALLBACK

int rp23xx_spi0register(FAR struct spi_dev_s *dev,
                        spi_mediachange_t callback, void *arg)
{
  return OK;
}

int rp23xx_spi1register(FAR struct spi_dev_s *dev,
                        spi_mediachange_t callback, void *arg)
{
  return OK;
}

#endif /* CONFIG_SPI_CALLBACK */
