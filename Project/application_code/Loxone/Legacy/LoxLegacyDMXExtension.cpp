//
//  LoxLegacyDMXExtension.cpp
//
//  Created by Markus Fritze on 03.03.19.
//  Copyright (c) 2019 Markus Fritze. All rights reserved.
//
//  DMX-512 output on the RS485 port (USART3 TX on PB10, transceiver enable on PC4/PC5).
//  USART3 is driven at register level with DMA1 channel 2, so this extension must not
//  run together with the Modbus extension, which uses the same port.
//

#include "LoxLegacyDMXExtension.hpp"
#include "LED.hpp"
#include "stm32f1xx_hal.h"
#include <__cross_studio_io.h>
#include <stdlib.h>
#include <string.h>

// Version reported to the Miniserver (16.3.3.17). If it is lower than the version the Miniserver
// requires, the Miniserver sends a firmware update.
#define DMX_FIRMWARE_VERSION 16030317

#define DMX_BAUDRATE 250000
// A 0x00 byte at this rate holds the line low for 9 bits (99us break, DMX needs >= 88us),
// followed by 2 stop bits (22us mark-after-break, DMX needs >= 8us).
#define DMX_BREAK_BAUDRATE 90909
#define DMX_FRAME_MS 23 // 513 slots * 11 bits * 4us = 22.6ms

typedef struct __attribute__((__packed__)) {
  DMX_Actor actor;
  uint32_t DeviceId;
} DMX_Dimming;

typedef struct __attribute__((__packed__)) {
  DMX_Actor actor;
  uint16_t Time; // bit 0-13: time in 100ms, bit 14: time unit is 1s, bit 15: jump
  uint16_t unused;
} DMX_Composite;

LoxLegacyDMXExtension::LoxLegacyDMXExtension(LoxCANBaseDriver &driver, uint32_t serial)
  : LoxLegacyExtension(driver, (serial & 0xFFFFFF) | (eDeviceType_t_DMXExtension << 24), eDeviceType_t_DMXExtension, 0, DMX_FIRMWARE_VERSION, fragData, sizeof(fragData)) {
}

void LoxLegacyDMXExtension::set_channel(int channel, uint8_t value, bool gamma, uint16_t stepPer10ms) {
  if (channel < 0 or channel >= DMX_CHANNELS)
    return;
  this->target[channel] = value << 8;
  this->step[channel] = stepPer10ms;
  if (gamma)
    this->gammaMask[channel >> 3] |= 1 << (channel & 7);
  else
    this->gammaMask[channel >> 3] &= ~(1 << (channel & 7));
}

/***
 *  Standard actors fade with a fixed slewrate, Smart actors fade all channels over the same time.
 ***/
void LoxLegacyDMXExtension::set_actor(const DMX_Actor &actor, uint32_t fadeMs, bool timedFade) {
  static const uint8_t channelCount[4] = {1, 3, 4, 4};
  const int kind = actor.Type & 7;
  if (kind > 3)
    return;
  const bool isLumitech = kind == 3;
  const bool gamma = (actor.Slewrate & 0x80) == 0x80;
  const uint32_t slewrate = actor.Slewrate & 0x7F;
  uint16_t slewStep = 0;
  if (slewrate) {
    slewStep = slewrate * 255 * 256 / 10000;
    if (slewStep == 0)
      slewStep = 1;
  }
#if DEBUG
  debug_printf("DMX type:%d ch:%d data:%d %d %d %d slew:%d gamma:%d fade:%dms\n", actor.Type, actor.Channel + 1, actor.Data[0], actor.Data[1], actor.Data[2], actor.Data[3], slewrate, gamma, fadeMs);
#endif
  for (int i = 0; i < channelCount[kind]; ++i) {
    const int channel = actor.Channel + i;
    if (channel >= DMX_CHANNELS)
      break;
    uint16_t s = slewStep;
    if (timedFade) {
      s = 0;
      if (fadeMs >= 10) {
        uint32_t distance = abs(int(actor.Data[i] << 8) - int(this->level[channel]));
        s = distance * 10 / fadeMs;
        if (s == 0)
          s = 1;
      }
    }
    // the first Lumitech slot selects the mode (Dual White/RGB), it must not fade or be gamma corrected
    if (isLumitech and i == 0)
      set_channel(channel, actor.Data[i], false, 0);
    else
      set_channel(channel, actor.Data[i], gamma, s);
  }
}

/***
 *  Continuously sends DMX frames: break, mark-after-break, start code and 512 slots.
 ***/
void LoxLegacyDMXExtension::vDMXTask(void *pvParameters) {
  LoxLegacyDMXExtension *_this = (LoxLegacyDMXExtension *)pvParameters;
  const uint32_t pclk = HAL_RCC_GetPCLK1Freq();
  const uint32_t brrData = pclk / DMX_BAUDRATE;
  const uint32_t brrBreak = pclk / DMX_BREAK_BAUDRATE;
  while (1) {
    USART3->BRR = brrBreak;
    USART3->SR = ~USART_SR_TC;
    USART3->DR = 0x00;
    while (!(USART3->SR & USART_SR_TC)) {
    }
    USART3->BRR = brrData;

    DMA1_Channel2->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF2;
    DMA1_Channel2->CPAR = (uint32_t)&USART3->DR;
    DMA1_Channel2->CMAR = (uint32_t)_this->frame;
    DMA1_Channel2->CNDTR = sizeof(_this->frame);
    USART3->SR = ~USART_SR_TC;
    DMA1_Channel2->CCR = DMA_CCR_MINC | DMA_CCR_DIR | DMA_CCR_EN;

    ctl_timeout_wait(ctl_get_current_time() + DMX_FRAME_MS);
    while (DMA1_Channel2->CNDTR or !(USART3->SR & USART_SR_TC)) {
      ctl_timeout_wait(ctl_get_current_time() + 1);
    }
  }
}

void LoxLegacyDMXExtension::Startup(void) {
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_USART3_CLK_ENABLE();
  __HAL_RCC_DMA1_CLK_ENABLE();

  // The MAX3485 RX enable is negated, so both enable pins high means transmit. DMX only transmits.
  GPIO_InitTypeDef gpio = {0};
  gpio.Pin = GPIO_PIN_4 | GPIO_PIN_5;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOC, &gpio);
  HAL_GPIO_WritePin(GPIOC, GPIO_PIN_4 | GPIO_PIN_5, GPIO_PIN_SET);

  gpio.Pin = GPIO_PIN_10; // USART3_TX
  gpio.Mode = GPIO_MODE_AF_PP;
  gpio.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(GPIOB, &gpio);

  USART3->CR1 = 0;
  USART3->CR2 = USART_CR2_STOP_1; // 2 stop bits
  USART3->CR3 = USART_CR3_DMAT;
  USART3->BRR = HAL_RCC_GetPCLK1Freq() / DMX_BAUDRATE;
  USART3->CR1 = USART_CR1_UE | USART_CR1_TE;

#define DMXSTACKSIZE 256
  static unsigned sDMXTaskStack[1 + DMXSTACKSIZE + 1];
  static CTL_TASK_t sDMXTask;
  sDMXTaskStack[0] = sDMXTaskStack[1 + DMXSTACKSIZE] = 0xfacefeed; // put marker values at the words before/after the stack
  ctl_task_run(&sDMXTask, 0x02, LoxLegacyDMXExtension::vDMXTask, this, "DMX", DMXSTACKSIZE, sDMXTaskStack + 1, 0);
}

/***
 *  Advance all fades and render the DMX frame
 ***/
void LoxLegacyDMXExtension::Timer10ms(void) {
  LoxLegacyExtension::Timer10ms();
  for (int channel = 0; channel < DMX_CHANNELS; ++channel) {
    uint16_t current = this->level[channel];
    const uint16_t goal = this->target[channel];
    if (current != goal) {
      const uint16_t s = this->step[channel];
      const uint16_t distance = current < goal ? goal - current : current - goal;
      if (s == 0 or distance <= s)
        current = goal;
      else if (current < goal)
        current += s;
      else
        current -= s;
      this->level[channel] = current;
    }
    uint8_t value = current >> 8;
    if (this->gammaMask[channel >> 3] & (1 << (channel & 7)))
      value = (value * value) / 255;
    this->frame[1 + channel] = value;
  }
}

void LoxLegacyDMXExtension::PacketToExtension(LoxCanMessage &message) {
  switch (message.commandLegacy) {
  case identify_LED:
    // with a manufacturer and device id the Miniserver identifies an RDM device, which is not supported
    if (message.value16 == 0 or message.value32 == 0)
      LoxLegacyExtension::PacketToExtension(message);
    break;
  case dmx_search:
    // RDM is not supported, so always report that no devices were found
    sendCommandWithValues(dmx_search_last_reply_high, 0, 0, 0);
    break;
  case DMX_learn: {
    const int channel = message.data[0] | (message.data[1] << 8); // 1..512
    set_channel(channel - 1, message.data[2], false, 0);
    break;
  }
  default:
    LoxLegacyExtension::PacketToExtension(message);
    break;
  }
}

void LoxLegacyDMXExtension::FragmentedPacketToExtension(LoxMsgLegacyFragmentedCommand_t fragCommand, const void *fragData, int size) {
  switch (fragCommand) {
  case FragCmd_DMX_actor:
    if (size >= sizeof(DMX_Actor))
      set_actor(*(const DMX_Actor *)fragData, 0, false);
    break;
  case FragCmd_DMX_dimming:
    if (size >= sizeof(DMX_Dimming)) {
      DMX_Dimming package = *(const DMX_Dimming *)fragData;
      if ((package.DeviceId >> 28) == 0xD) // these dimmers do not support a slewrate
        package.actor.Slewrate &= 0x80;
      set_actor(package.actor, 0, false);
    }
    break;
  case FragCmd_DMX_composite_actor:
    if (size >= sizeof(DMX_Composite)) {
      const DMX_Composite *package = (const DMX_Composite *)fragData;
      uint32_t fadeMs = (package->Time & 0x3FFF) * 100;
      if (package->Time & 0x4000)
        fadeMs *= 10;
      if (package->Time & 0x8000)
        fadeMs = 0;
      set_actor(package->actor, fadeMs, true);
    }
    break;
  case FragCmd_DMX_init_rdm_device: // RDM is not supported
    break;
  default:
    LoxLegacyExtension::FragmentedPacketToExtension(fragCommand, fragData, size);
    break;
  }
}

void LoxLegacyDMXExtension::StartRequest() {
  sendCommandWithValues(config_checksum, 0, 0, 0); // required, otherwise it is considered offline
}
